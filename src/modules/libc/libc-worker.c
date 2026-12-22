#include "libc-internal.h"
#include "dyna-class.h"

#define JS_WORKER_QUEUE_MAX_BYTES ((size_t)256 << 20)

#ifdef USE_WORKER
// A Worker handle (ctl set), a worker's Worker.parent (ctl NULL) or a MessagePort; closed: pipes and handlers released
typedef struct {
    JSWorkerMessagePipe* recv_pipe;
    JSWorkerMessagePipe* send_pipe;
    JSWorkerMessageHandler* msg_handler;
    JSWorkerMessageHandler* err_handler;
    JSWorkerCtl* ctl;
    JSValue dead_onmessage;
    JSValue dead_onerror;
    int closed;
} JSWorkerData;

typedef struct {
    char* filename;
    char* basename;
    int is_source;
    JSWorkerMessagePipe *recv_pipe, *send_pipe;
    JSWorkerCtl* ctl;
} WorkerFuncArgs;

typedef struct {
    int ref_count;
    struct list_head link;
    size_t size;
    uint64_t buf[0];
} JSSABHeader;

#define JS_WORKER_LIVE_MAX 256
#define JS_WORKER_THREAD_STACK_BYTES ((size_t)JS_DEFAULT_STACK_SIZE * 8)
#endif


#ifdef USE_WORKER
static struct list_head sab_registry = LIST_HEAD_INIT(sab_registry);

static pthread_mutex_t sab_registry_mutex = PTHREAD_MUTEX_INITIALIZER;

static JSContext* (*js_worker_new_context_func)(JSRuntime* rt);

static int atomic_add_int(int* ptr, int v)
{
    return atomic_fetch_add((_Atomic(uint32_t)*)ptr, v) + v;
}

void* js_sab_alloc(void* opaque, size_t size)
{
    JSSABHeader* sab;
    sab = malloc(sizeof(JSSABHeader) + size);
    if (!sab)
        return NULL;
    sab->ref_count = 1;
    sab->size = size;
    pthread_mutex_lock(&sab_registry_mutex);
    list_add_tail(&sab->link, &sab_registry);
    pthread_mutex_unlock(&sab_registry_mutex);
    return sab->buf;
}

void js_sab_free(void* opaque, void* ptr)
{
    JSSABHeader* sab;
    int ref_count;
    sab = (JSSABHeader*)((uint8_t*)ptr - sizeof(JSSABHeader));
    ref_count = atomic_add_int(&sab->ref_count, -1);
    assert(ref_count >= 0);
    if (ref_count == 0) {
        pthread_mutex_lock(&sab_registry_mutex);
        list_del(&sab->link);
        pthread_mutex_unlock(&sab_registry_mutex);
        free(sab);
    }
}

void js_sab_dup(void* opaque, void* ptr)
{
    JSSABHeader* sab;
    sab = (JSSABHeader*)((uint8_t*)ptr - sizeof(JSSABHeader));
    atomic_add_int(&sab->ref_count, 1);
}

int js_sab_valid_ptr(void* opaque, void* ptr, size_t byte_length,
    size_t max_byte_length)
{
    struct list_head* el;
    int valid = 0;

    pthread_mutex_lock(&sab_registry_mutex);
    list_for_each(el, &sab_registry)
    {
        JSSABHeader* sab = list_entry(el, JSSABHeader, link);
        if (sab->buf == ptr && byte_length <= sab->size
            && (max_byte_length == (size_t)UINT32_MAX
                || max_byte_length <= sab->size)) {
            valid = 1;
            break;
        }
    }
    pthread_mutex_unlock(&sab_registry_mutex);
    return valid;
}

static JSWorkerMessagePipe* js_new_message_pipe(void)
{
    JSWorkerMessagePipe* ps;

    ps = calloc(1, sizeof(*ps));
    if (!ps)
        return NULL;
#ifdef _WIN32
    if (js_waker_init(&ps->waker)) {
        free(ps);
        return NULL;
    }
#else
    js_worker_pipe_wake_init(ps);
#endif
    ps->ref_count = 1;
    atomic_init(&ps->stub.next, NULL);
    atomic_init(&ps->tail, &ps->stub);
    ps->head = &ps->stub;
    return ps;
}

void js_pipe_enqueue(JSWorkerMessagePipe* ps, JSWorkerMessage* msg)
{
    JSWorkerMsgNode* prev;

    atomic_store_explicit(&msg->node.next, NULL, memory_order_relaxed);
    prev = atomic_exchange_explicit(&ps->tail, &msg->node, memory_order_seq_cst);
    atomic_store_explicit(&prev->next, &msg->node, memory_order_release);
    if (atomic_load_explicit(&ps->pending, memory_order_seq_cst) == 0) {
        atomic_store_explicit(&ps->pending, 1, memory_order_release);
        js_worker_pipe_kick(ps);
    }
}

JSWorkerMessage* js_pipe_pop(JSWorkerMessagePipe* ps)
{
    JSWorkerMsgNode* head = ps->head;
    JSWorkerMsgNode* next = atomic_load_explicit(&head->next, memory_order_acquire);

    if (head == &ps->stub) {
        if (!next)
            return NULL;
        ps->head = next;
        head = next;
        next = atomic_load_explicit(&head->next, memory_order_acquire);
    }
    if (next) {
        ps->head = next;
        return (JSWorkerMessage*)head;
    }
    if (head != atomic_load_explicit(&ps->tail, memory_order_acquire)) {
        while ((next = atomic_load_explicit(&head->next, memory_order_acquire)) == NULL)
            dyn_spin_pause();
        ps->head = next;
        return (JSWorkerMessage*)head;
    }
    atomic_store_explicit(&ps->stub.next, NULL, memory_order_relaxed);
    {
        JSWorkerMsgNode* prev = atomic_exchange_explicit(&ps->tail, &ps->stub, memory_order_acq_rel);
        atomic_store_explicit(&prev->next, &ps->stub, memory_order_release);
    }
    while ((next = atomic_load_explicit(&head->next, memory_order_acquire)) == NULL)
        dyn_spin_pause();
    ps->head = next;
    return (JSWorkerMessage*)head;
}

static JSWorkerMessagePipe* js_dup_message_pipe(JSWorkerMessagePipe* ps)
{
    atomic_add_int(&ps->ref_count, 1);
    return ps;
}

void js_dup_message_pipe_ref(JSWorkerMessagePipe* ps)
{
    atomic_add_int(&ps->ref_count, 1);
}

static void* dyn_wmsg_malloc(size_t n)
{
    if (dyn_wmsg_alloc_fn)
        return dyn_wmsg_alloc_fn(n);
    return malloc(n);
}

void dyn_wmsg_free(void* p)
{
    if (dyn_wmsg_free_fn) {
        dyn_wmsg_free_fn(p);
        return;
    }
    free(p);
}

void js_free_message_pipe(JSWorkerMessagePipe* ps)
{
    JSWorkerMessage* msg;
    int ref_count;

    if (!ps)
        return;

    ref_count = atomic_add_int(&ps->ref_count, -1);
    assert(ref_count >= 0);
    if (ref_count == 0) {
        while ((msg = js_pipe_pop(ps)) != NULL)
            js_free_message(msg);
#ifdef _WIN32
        js_waker_close(&ps->waker);
#else
        js_worker_pipe_wake_destroy(ps);
#endif
        free(ps);
    }
}


static int js_pipe_push(JSWorkerMessagePipe* ps, const uint8_t* data, size_t len,
    uint8_t** sab_tab, size_t sab_tab_len);
static JSClassID js_mport_class_id;

JSWorkerMessageHandler* js_port_handler_new(JSContext* ctx, JSWorkerMessagePipe* recv_pipe, int is_error)
{
    JSThreadState* ts = JS_GetRuntimeOpaque(JS_GetRuntime(ctx));
    JSWorkerMessageHandler* h;

    if (!ts) {
        JS_ThrowInternalError(ctx, "no event loop in this runtime");
        return NULL;
    }
    h = js_mallocz(ctx, sizeof(*h));
    if (!h)
        return NULL;
    h->recv_pipe = js_dup_message_pipe(recv_pipe);
    h->on_message_func = JS_NULL;
    h->owner = JS_UNDEFINED;
    h->is_error = is_error;
#ifndef _WIN32
    if (js_port_wake_attach(ts, h) < 0) {
        js_free_message_pipe(h->recv_pipe);
        js_free(ctx, h);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
#endif
    list_add_tail(&h->link, &ts->port_list);
    if (!is_error)
        ts->n_msg_ports++;
    return h;
}

static void js_free_port(JSRuntime* rt, JSWorkerMessageHandler* port)
{
    if (port) {
        JSValue owner = port->owner;
        JSThreadState* ts = JS_GetRuntimeOpaque(rt);
        if (ts)
            ts->port_gen++;
#ifndef _WIN32
        js_port_wake_detach(ts, port);
#endif
        if (port->link.prev) {
            list_del(&port->link);
            if (ts && !port->is_error && ts->n_msg_ports > 0)
                ts->n_msg_ports--;
        }
        js_free_message_pipe(port->recv_pipe);
        JS_FreeValueRT(rt, port->on_message_func);
        js_free_rt(rt, port);
        JS_FreeValueRT(rt, owner);
    }
}

static JSWorkerCtl* js_ctl_new(void)
{
    JSWorkerCtl* c = calloc(1, sizeof(*c));

    if (!c)
        return NULL;
#ifdef _WIN32
    if (js_waker_init(&c->wake)) {
        free(c);
        return NULL;
    }
#else
    js_wctl_wake_init(c);
#endif
    c->ref_count = 2;
    return c;
}

static void js_ctl_unref_n(JSWorkerCtl* c, int n)
{
    if (c && atomic_add_int(&c->ref_count, -n) == 0) {
        js_free_message_pipe(atomic_load_explicit(&c->err_pipe, memory_order_acquire));
#ifdef _WIN32
        js_waker_close(&c->wake);
#else
        js_wctl_wake_destroy(c);
#endif
        free(c);
    }
}

static void js_ctl_unref(JSWorkerCtl* c)
{
    js_ctl_unref_n(c, 1);
}

static JSWorkerMessagePipe* js_ctl_err_pipe(JSWorkerCtl* c)
{
    JSWorkerMessagePipe *p = atomic_load_explicit(&c->err_pipe, memory_order_acquire), *np;

    if (p)
        return p;
    np = js_new_message_pipe();
    if (!np)
        return NULL;
    if (atomic_compare_exchange_strong(&c->err_pipe, &p, np))
        return np;
    js_free_message_pipe(np);
    return p;
}

static JSWorkerData* wd_get(JSContext* ctx, JSValueConst v)
{
    JSWorkerData* d = JS_GetOpaque(v, js_worker_class_id);

    if (!d)
        d = JS_GetOpaque(v, js_mport_class_id);
    if (!d)
        JS_ThrowTypeError(ctx, "not a Worker or MessagePort");
    return d;
}

static JSWorkerData* wd_alloc(JSContext* ctx)
{
    JSWorkerData* d = js_mallocz(ctx, sizeof(*d));

    if (d) {
        d->dead_onmessage = JS_NULL;
        d->dead_onerror = JS_NULL;
    }
    return d;
}

static void wd_release(JSRuntime* rt, JSWorkerData* d, int terminate)
{
    if (d->closed)
        return;
    d->closed = 1;
    if (d->msg_handler) {
        JSWorkerMessageHandler* h = d->msg_handler;
        d->msg_handler = NULL;
        d->dead_onmessage = JS_DupValueRT(rt, h->on_message_func);
        js_free_port(rt, h);
    }
    if (d->err_handler) {
        JSWorkerMessageHandler* h = d->err_handler;
        d->err_handler = NULL;
        d->dead_onerror = JS_DupValueRT(rt, h->on_message_func);
        js_free_port(rt, h);
    }
    if (terminate && d->ctl) {
        atomic_store_explicit(&d->ctl->terminated, 1, memory_order_release);
#ifdef _WIN32
        js_waker_signal(&d->ctl->wake);
#else
        js_wctl_wake_signal(d->ctl);
#endif
    }
    js_free_message_pipe(d->recv_pipe);
    js_free_message_pipe(d->send_pipe);
    d->recv_pipe = d->send_pipe = NULL;
}

static void wd_destroy(JSRuntime* rt, JSWorkerData* worker)
{
    JSWorkerMessageHandler* mh = worker->msg_handler;
    JSWorkerMessageHandler* eh = worker->err_handler;

    worker->msg_handler = worker->err_handler = NULL;
    js_free_port(rt, mh);
    js_free_port(rt, eh);
    js_free_message_pipe(worker->recv_pipe);
    js_free_message_pipe(worker->send_pipe);
    js_ctl_unref(worker->ctl);
    JS_FreeValueRT(rt, worker->dead_onmessage);
    JS_FreeValueRT(rt, worker->dead_onerror);
    js_free_rt(rt, worker);
}

static void wd_mark(JSRuntime* rt, JSWorkerData* worker, JS_MarkFunc* mark_func)
{
    if (worker->msg_handler)
        JS_MarkValue(rt, worker->msg_handler->on_message_func, mark_func);
    if (worker->err_handler)
        JS_MarkValue(rt, worker->err_handler->on_message_func, mark_func);
    JS_MarkValue(rt, worker->dead_onmessage, mark_func);
    JS_MarkValue(rt, worker->dead_onerror, mark_func);
}

void js_worker_finalizer(JSRuntime* rt, JSValue val)
{
    JSWorkerData* worker = JS_GetOpaque(val, js_worker_class_id);
    if (worker)
        wd_destroy(rt, worker);
}

void js_worker_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    JSWorkerData* worker = JS_GetOpaque(val, js_worker_class_id);
    if (worker)
        wd_mark(rt, worker, mark_func);
}

static void js_mport_finalizer(JSRuntime* rt, JSValue val)
{
    JSWorkerData* worker = JS_GetOpaque(val, js_mport_class_id);
    if (worker)
        wd_destroy(rt, worker);
}

static void js_mport_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    JSWorkerData* worker = JS_GetOpaque(val, js_mport_class_id);
    if (worker)
        wd_mark(rt, worker, mark_func);
}

static int js_worker_interrupt(JSRuntime* rt, void* opaque)
{
    JSThreadState* ts = JS_GetRuntimeOpaque(rt);

    if (ts && ts->wctl && atomic_load_explicit(&ts->wctl->terminated, memory_order_relaxed))
        return 1;
    return js_std_interrupt_handler(rt, opaque);
}

static void* worker_func(void* opaque)
{
    WorkerFuncArgs* args = opaque;
    JSWorkerCtl* ctl = args->ctl;
    JSRuntime* rt;
    JSThreadState* ts;
    JSContext* ctx;
    JSValue val;

    dyn_thread_name("dyn-worker");
    rt = JS_NewRuntime();
    if (rt == NULL) {
        fprintf(stderr, "JS_NewRuntime failure");
        exit(1);
    }
    js_std_apply_budgets(rt);
    js_std_init_handlers(rt);

    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);

    ts = JS_GetRuntimeOpaque(rt);
    ts->recv_pipe = args->recv_pipe;
    ts->send_pipe = args->send_pipe;
    ts->wctl = ctl;
#ifndef _WIN32
    (void)js_wctl_wake_attach(ts, ctl);
#endif

    ctx = js_worker_new_context_func(rt);
    if (ctx == NULL) {
        fprintf(stderr, "JS_NewContext failure");
        free(args->filename);
        free(args->basename);
        free(args);
        atomic_fetch_sub_explicit(&js_live_worker_threads, 1, memory_order_release);
        js_main_loop_wake();
        js_std_free_handlers(rt);
        JS_FreeRuntime(rt);
        js_ctl_unref(ctl);
        return NULL;
    }

    JS_SetCanBlock(rt, TRUE);
    JS_SetInterruptHandler(rt, js_worker_interrupt, NULL);

    if (atomic_load_explicit(&ctl->terminated, memory_order_acquire))
        val = JS_UNDEFINED;
    else if (js_std_add_helpers(ctx, -1, NULL) < 0)
        val = JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowInternalError(ctx, "cannot install the worker globals");
    else if (args->is_source) {
        val = JS_Eval(ctx, args->filename, strlen(args->filename), "<worker>",
            JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
        if (!JS_IsException(val))
            val = JS_EvalFunction(ctx, val);
    } else
        val = JS_LoadModule(ctx, args->basename, args->filename);
    free(args->filename);
    free(args->basename);
    free(args);
    val = js_std_await(ctx, val);
    if (JS_IsException(val))
        js_std_dump_error(ctx);
    JS_FreeValue(ctx, val);

    js_std_loop(ctx);

    atomic_fetch_sub_explicit(&js_live_worker_threads, 1, memory_order_release);
    js_main_loop_wake();

    JS_FreeContext(ctx);
    js_std_free_handlers(rt);
    JS_FreeRuntime(rt);
    js_ctl_unref(ctl);
    return NULL;
}

JSValue js_worker_ctor_internal(JSContext* ctx, JSValueConst new_target,
    JSWorkerMessagePipe* recv_pipe,
    JSWorkerMessagePipe* send_pipe)
{
    JSValue obj = JS_UNDEFINED, proto;
    JSWorkerData* s;

    if (JS_IsUndefined(new_target)) {
        proto = JS_GetClassProto(ctx, js_worker_class_id);
    } else {
        proto = JS_GetPropertyStr(ctx, new_target, "prototype");
        if (JS_IsException(proto))
            goto fail;
    }
    obj = JS_NewObjectProtoClass(ctx, proto, js_worker_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj))
        goto fail;
    s = wd_alloc(ctx);
    if (!s)
        goto fail;
    s->recv_pipe = js_dup_message_pipe(recv_pipe);
    s->send_pipe = js_dup_message_pipe(send_pipe);

    JS_SetOpaque(obj, s);
    return obj;
fail:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

JSValue js_worker_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSThreadState* ts = JS_GetRuntimeOpaque(rt);
    WorkerFuncArgs* args = NULL;
    JSWorkerObjRef* wref;
    pthread_t tid;
    pthread_attr_t attr;
    JSValue obj = JS_UNDEFINED;
    int ret, is_source = 0;
    const char *filename = NULL, *basename = NULL;
    JSAtom basename_atom;

    if (!is_main_thread(rt))
        return JS_ThrowTypeError(ctx, "Worker: cannot create a worker inside a worker");
    if (argc < 1 || JS_IsUndefined(argv[0]) || JS_IsNull(argv[0]))
        return JS_ThrowTypeError(ctx, "Worker: script must be a path string");

    basename_atom = JS_GetScriptOrModuleName(ctx, 1);
    if (basename_atom == JS_ATOM_NULL) {
        return JS_ThrowTypeError(ctx, "Worker: could not determine calling script or module name");
    }
    basename = JS_AtomToCString(ctx, basename_atom);
    JS_FreeAtom(ctx, basename_atom);
    if (!basename)
        goto fail;

    if (argc > 1 && JS_IsObject(argv[1])) {
        JSValue ev = JS_GetPropertyStr(ctx, argv[1], "eval");
        int b;
        if (JS_IsException(ev))
            goto fail;
        b = JS_ToBool(ctx, ev);
        JS_FreeValue(ctx, ev);
        if (b < 0)
            goto fail;
        is_source = b;
    }

    {
        size_t flen;
        filename = JS_ToCStringLen(ctx, &flen, argv[0]);
        if (!filename)
            goto fail;
        if (strlen(filename) != flen) {
            JS_ThrowTypeError(ctx, is_source ? "Worker: source contains a NUL byte" : "Worker: script path contains a NUL byte");
            goto fail;
        }
    }

    args = malloc(sizeof(*args));
    if (!args)
        goto oom_fail;
    memset(args, 0, sizeof(*args));
    args->filename = strdup(filename);
    args->basename = strdup(basename);
    args->is_source = is_source;
    if (!args->filename || !args->basename)
        goto oom_fail;

    if (atomic_load_explicit(&js_live_worker_threads, memory_order_relaxed) >= JS_WORKER_LIVE_MAX) {
        JS_ThrowRangeError(ctx, "Worker: %d workers are already running", JS_WORKER_LIVE_MAX);
        goto fail;
    }
    args->recv_pipe = js_new_message_pipe();
    if (!args->recv_pipe)
        goto oom_fail;
    args->send_pipe = js_new_message_pipe();
    if (!args->send_pipe)
        goto oom_fail;
    args->ctl = js_ctl_new();
    if (!args->ctl)
        goto oom_fail;

    obj = js_worker_ctor_internal(ctx, new_target,
        args->send_pipe, args->recv_pipe);
    if (JS_IsException(obj))
        goto fail;
    ((JSWorkerData*)JS_GetOpaque(obj, js_worker_class_id))->ctl = args->ctl;

    wref = js_mallocz(ctx, sizeof(*wref));
    if (!wref) {
        JS_FreeValue(ctx, obj);
        obj = JS_EXCEPTION;
        goto fail_ctl;
    }
    wref->obj = JS_DupValue(ctx, obj);
    list_add_tail(&wref->link, &ts->worker_obj_list);

    if (!ts->recv_pipe)
        (void)js_loop_poster_ensure(ts);
    atomic_fetch_add_explicit(&js_live_worker_threads, 1, memory_order_relaxed);
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, JS_WORKER_THREAD_STACK_BYTES);
    ret = pthread_create(&tid, &attr, worker_func, args);
    pthread_attr_destroy(&attr);
    if (ret != 0) {
        JS_ThrowTypeError(ctx, "Worker: could not create worker");
        atomic_fetch_sub_explicit(&js_live_worker_threads, 1, memory_order_relaxed);
        list_del(&wref->link);
        JS_FreeValue(ctx, wref->obj);
        js_free(ctx, wref);
        goto fail_ctl;
    }
    JS_FreeCString(ctx, basename);
    JS_FreeCString(ctx, filename);
    return obj;
oom_fail:
    JS_ThrowOutOfMemory(ctx);
    goto fail;
fail_ctl:
    js_ctl_unref(args->ctl);
    args->ctl = NULL;
fail:
    JS_FreeCString(ctx, basename);
    JS_FreeCString(ctx, filename);
    if (args) {
        free(args->filename);
        free(args->basename);
        js_free_message_pipe(args->recv_pipe);
        js_free_message_pipe(args->send_pipe);
        js_ctl_unref_n(args->ctl, 2);
        free(args);
    }
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue js_worker_post_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv);

JSValue js_worker_postMessage(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue prep, args[2], r, tr = JS_UNDEFINED;
    JSValueConst a[2];

    if (!wd_get(ctx, this_val))
        return JS_EXCEPTION;
    a[0] = argc > 0 ? argv[0] : JS_UNDEFINED;
    a[1] = argc > 1 ? argv[1] : JS_UNDEFINED;
    if (JS_IsObject(a[1]) && JS_IsArray(ctx, a[1]) == 0) {
        tr = JS_GetPropertyStr(ctx, a[1], "transfer");
        if (JS_IsException(tr))
            return tr;
        a[1] = tr;
    }
    if (!JS_IsObject(a[1]) || !js_streams_loaded(ctx)) {
        r = js_worker_post_impl(ctx, this_val, 2, a);
        JS_FreeValue(ctx, tr);
        return r;
    }
    prep = js_streams_transfer_prepare(ctx, a[0], a[1]);
    if (JS_IsException(prep)) {
        JS_FreeValue(ctx, tr);
        return prep;
    }
    if (JS_IsUndefined(prep)) {
        r = js_worker_post_impl(ctx, this_val, 2, a);
        JS_FreeValue(ctx, tr);
        return r;
    }
    JS_FreeValue(ctx, tr);
    args[0] = JS_GetPropertyUint32(ctx, prep, 0);
    args[1] = JS_IsException(args[0]) ? JS_EXCEPTION : JS_GetPropertyUint32(ctx, prep, 1);
    if (JS_IsException(args[1])) {
        JS_FreeValue(ctx, args[0]);
        JS_FreeValue(ctx, prep);
        return JS_EXCEPTION;
    }
    r = js_worker_post_impl(ctx, this_val, 2, args);
    if (JS_IsException(r)) {
        JSValue exc = JS_GetException(ctx);
        JSValue abort = JS_GetPropertyUint32(ctx, prep, 2);
        if (!JS_IsException(abort) && JS_IsFunction(ctx, abort))
            JS_FreeValue(ctx, JS_Call(ctx, abort, JS_UNDEFINED, 1, (JSValueConst*)&exc));
        if (JS_HasException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, abort);
        JS_Throw(ctx, exc);
    } else {
        JSValue commit = JS_GetPropertyUint32(ctx, prep, 3);
        if (JS_IsException(commit)) {
            JS_FreeValue(ctx, r);
            r = JS_EXCEPTION;
        } else if (JS_IsFunction(ctx, commit)) {
            JSValue c = JS_Call(ctx, commit, JS_UNDEFINED, 0, NULL);
            if (JS_IsException(c)) {
                JS_FreeValue(ctx, r);
                r = JS_EXCEPTION;
            } else {
                JS_FreeValue(ctx, c);
            }
        }
        JS_FreeValue(ctx, commit);
    }
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    JS_FreeValue(ctx, prep);
    return r;
}

// Classifies one transfer-list entry into xfer (ArrayBuffer) or pxfer (MessagePort); 0 ok, -1 exception thrown
static int js_post_take_entry(JSContext* ctx, JSValueConst this_val, JSWorkerData* worker, JSValue e,
    uint32_t ti, JSValue* xfer, uint32_t* nbuf, JSValue* pxfer, uint32_t* nport)
{
    JSWorkerData* pd = JS_GetOpaque(e, js_mport_class_id);
    JSValue buf = JS_UNDEFINED, glob, abctor;
    int is_buf = 0, is_ab, is_sab = 0;
    uint32_t j;

    if (pd) {
        int dup = 0;
        for (j = 0; j < *nport; j++)
            dup |= JS_VALUE_GET_PTR(pxfer[j]) == JS_VALUE_GET_PTR(e);
        if (pd->closed || !pd->recv_pipe)
            js_throw_dom_exception(ctx, "DataCloneError", "Worker.postMessage: transfer[%u] is a detached or closed MessagePort", ti);
        else if (dup)
            js_throw_dom_exception(ctx, "DataCloneError", "Worker.postMessage: transfer[%u] lists the same MessagePort twice", ti);
        else if (JS_VALUE_GET_PTR(e) == JS_VALUE_GET_PTR(this_val) || pd->recv_pipe == worker->send_pipe)
            js_throw_dom_exception(ctx, "DataCloneError", "Worker.postMessage: transfer[%u] is the target port", ti);
        else {
            pxfer[(*nport)++] = e;
            return 0;
        }
        JS_FreeValue(ctx, e);
        return -1;
    }
    {
        JSValue vb = JS_GetArrayBufferView(ctx, e, NULL, NULL, NULL);
        if (!JS_IsException(vb)) {
            buf = vb;
            is_buf = 1;
        } else {
            size_t ablen = 0;
            uint8_t* ab;
            JS_FreeValue(ctx, JS_GetException(ctx));
            ab = JS_GetArrayBuffer(ctx, &ablen, e);
            if (ab || !JS_HasException(ctx)) {
                if (JS_HasException(ctx))
                    JS_FreeValue(ctx, JS_GetException(ctx));
                buf = JS_DupValue(ctx, e);
                is_buf = 1;
            }
        }
    }
    JS_FreeValue(ctx, e);
    if (!is_buf) {
        JS_ThrowTypeError(ctx, "Worker.postMessage: transfer[%u] is not an ArrayBuffer", ti);
        return -1;
    }
    glob = JS_GetGlobalObject(ctx);
    abctor = JS_GetPropertyStr(ctx, glob, "ArrayBuffer");
    is_ab = JS_IsException(abctor) ? -1 : JS_IsInstanceOf(ctx, buf, abctor);
    if (is_ab == 0) {
        JSValue sabctor = JS_GetPropertyStr(ctx, glob, "SharedArrayBuffer");
        if (!JS_IsException(sabctor) && !JS_IsUndefined(sabctor) && !JS_IsNull(sabctor)) {
            is_sab = JS_IsInstanceOf(ctx, buf, sabctor);
            if (is_sab < 0)
                is_sab = 0;
        }
        JS_FreeValue(ctx, sabctor);
    }
    JS_FreeValue(ctx, abctor);
    JS_FreeValue(ctx, glob);
    if (is_ab <= 0) {
        JS_FreeValue(ctx, buf);
        if (is_ab < 0)
            return -1;
        if (is_sab)
            JS_ThrowTypeError(ctx, "Worker.postMessage: transfer[%u]: cannot transfer a SharedArrayBuffer", ti);
        else
            JS_ThrowTypeError(ctx,
                "Worker.postMessage: transfer[%u]: cannot transfer an ArrayBuffer or ArrayBufferView from another realm", ti);
        return -1;
    }
    if (JS_IsArrayBufferBorrowed(ctx, buf) || JS_IsArrayBufferImmutable(ctx, buf)) {
        BOOL imm = JS_IsArrayBufferImmutable(ctx, buf);
        JS_FreeValue(ctx, buf);
        JS_ThrowTypeError(ctx, imm ? "Worker.postMessage: transfer[%u] is an immutable ArrayBuffer" : "Worker.postMessage: transfer[%u] is in use by a running native call", ti);
        return -1;
    }
    xfer[(*nbuf)++] = buf;
    return 0;
}

static JSValue js_worker_post_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSWorkerData* worker = wd_get(ctx, this_val);
    JSWorkerMessagePipe* ps;
    size_t data_len = 0, sab_tab_len = 0, i;
    int queue_full, dead;
    uint8_t* data = NULL;
    JSWorkerMessage* msg = NULL;
    uint8_t** sab_tab = NULL;
    JSValue* xfer = NULL;
    JSValue* pxfer = NULL;
    uint32_t nxfer = 0, nbuf = 0, nport = 0, k;
    JSValue ret = JS_EXCEPTION;

    if (!worker)
        return JS_EXCEPTION;
    if (worker->closed || !worker->send_pipe)
        return JS_UNDEFINED;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        JSValue lv;
        if (!JS_IsObject(argv[1]) || JS_IsArray(ctx, argv[1]) != 1) {
            JS_ThrowTypeError(ctx, "Worker.postMessage: transfer must be an array");
            return JS_EXCEPTION;
        }
        lv = JS_GetPropertyStr(ctx, argv[1], "length");
        if (JS_IsException(lv) || JS_ToUint32(ctx, &nxfer, lv)) {
            JS_FreeValue(ctx, lv);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, lv);
        if (nxfer > 1024) {
            JS_ThrowRangeError(ctx, "Worker.postMessage: transfer too large");
            return JS_EXCEPTION;
        }
        if (nxfer) {
            xfer = (JSValue*)calloc(nxfer, sizeof(JSValue));
            pxfer = (JSValue*)calloc(nxfer, sizeof(JSValue));
            if (!xfer || !pxfer) {
                JS_ThrowOutOfMemory(ctx);
                goto done;
            }
            for (uint32_t ti = 0; ti < nxfer; ti++) {
                JSValue e = JS_GetPropertyUint32(ctx, argv[1], ti);
                if (JS_IsException(e))
                    goto done;
                if (js_post_take_entry(ctx, this_val, worker, e, ti, xfer, &nbuf, pxfer, &nport) < 0)
                    goto done;
            }
        }
    }

    ps = worker->send_pipe;
    if (likely(nport == 0 && nbuf == 0)) {
        int64_t tag = JS_VALUE_GET_TAG(argv[0]);
        uint8_t ptag = JS_WMSG_SERIALIZED;
        uint64_t pbits = 0;

        if (tag == JS_TAG_INT) {
            ptag = JS_WMSG_INT;
            pbits = (uint64_t)(uint32_t)JS_VALUE_GET_INT(argv[0]);
        } else if (tag == JS_TAG_UNDEFINED) {
            ptag = JS_WMSG_UNDEFINED;
        } else if (tag == JS_TAG_NULL) {
            ptag = JS_WMSG_NULL;
        } else if (tag == JS_TAG_BOOL) {
            ptag = JS_WMSG_BOOL;
            pbits = (uint64_t)(JS_VALUE_GET_BOOL(argv[0]) != 0);
        } else if (JS_TAG_IS_FLOAT64(tag)) {
            double dv = JS_VALUE_GET_FLOAT64(argv[0]);
            ptag = JS_WMSG_FLOAT64;
            memcpy(&pbits, &dv, sizeof(dv));
        }
        if (ptag != JS_WMSG_SERIALIZED) {
            dead = atomic_load_explicit((_Atomic(int)*)&ps->ref_count, memory_order_acquire) == 1;
            if (!dead) {
                size_t qb = 8;
                size_t prev_q = atomic_fetch_add_explicit(&ps->queued_bytes, qb, memory_order_relaxed);
                if (unlikely(prev_q > JS_WORKER_QUEUE_MAX_BYTES - qb)) {
                    atomic_fetch_sub_explicit(&ps->queued_bytes, qb, memory_order_relaxed);
                    JS_ThrowRangeError(ctx,
                        "Worker.postMessage: the receiver has %u MiB undelivered; "
                        "wait for it to drain",
                        (unsigned)(JS_WORKER_QUEUE_MAX_BYTES >> 20));
                    goto done;
                }
                msg = dyn_wmsg_malloc(sizeof(*msg));
                if (!msg) {
                    atomic_fetch_sub_explicit(&ps->queued_bytes, qb, memory_order_relaxed);
                    goto oom;
                }
                memset(msg, 0, sizeof(*msg));
                msg->q_bytes = qb;
                msg->prim_tag = ptag;
                msg->prim_bits = pbits;
                js_pipe_enqueue(ps, msg);
                msg = NULL;
            }
            ret = JS_UNDEFINED;
            goto done;
        }
    }

    data = JS_WriteObject3(ctx, &data_len, argv[0],
        JS_WRITE_OBJ_SAB | JS_WRITE_OBJ_REFERENCE,
        &sab_tab, &sab_tab_len, pxfer, nport);
    if (!data)
        goto done;

    dead = atomic_load_explicit((_Atomic(int)*)&ps->ref_count, memory_order_acquire) == 1;
    if (!dead) {
        size_t qb = data_len;
        if (qb > JS_WORKER_QUEUE_MAX_BYTES) {
            queue_full = 1;
        } else {
            size_t prev_q = atomic_fetch_add_explicit(&ps->queued_bytes, qb, memory_order_relaxed);
            queue_full = prev_q > JS_WORKER_QUEUE_MAX_BYTES - qb;
            if (queue_full)
                atomic_fetch_sub_explicit(&ps->queued_bytes, qb, memory_order_relaxed);
        }
        if (queue_full) {
            JS_ThrowRangeError(ctx,
                "Worker.postMessage: the receiver has %u MiB undelivered; "
                "wait for it to drain",
                (unsigned)(JS_WORKER_QUEUE_MAX_BYTES >> 20));
            goto done;
        }

        msg = dyn_wmsg_malloc(sizeof(*msg) + (data_len ? data_len : 1));
        if (!msg) {
            atomic_fetch_sub_explicit(&ps->queued_bytes, qb, memory_order_relaxed);
            goto oom;
        }
        memset(msg, 0, sizeof(*msg));
        msg->data = (uint8_t*)(msg + 1);
        if (data_len)
            memcpy(msg->data, data, data_len);
        msg->data_len = data_len;
        msg->q_bytes = qb;
        if (sab_tab_len > 0) {
            msg->sab_tab = dyn_wmsg_malloc(sizeof(msg->sab_tab[0]) * sab_tab_len);
            if (!msg->sab_tab) {
                atomic_fetch_sub_explicit(&ps->queued_bytes, qb, memory_order_relaxed);
                goto oom;
            }
            memcpy(msg->sab_tab, sab_tab, sizeof(msg->sab_tab[0]) * sab_tab_len);
        }
        if (nport > 0) {
            msg->ports = dyn_wmsg_malloc(sizeof(msg->ports[0]) * 2 * nport);
            if (!msg->ports) {
                atomic_fetch_sub_explicit(&ps->queued_bytes, qb, memory_order_relaxed);
                goto oom;
            }
            for (k = 0; k < nport; k++) {
                JSWorkerData* pd = JS_GetOpaque(pxfer[k], js_mport_class_id);
                msg->ports[2 * k] = js_dup_message_pipe(pd->recv_pipe);
                msg->ports[2 * k + 1] = js_dup_message_pipe(pd->send_pipe);
                msg->nports = k + 1;
            }
        }
        msg->sab_tab_len = sab_tab_len;
        for (i = 0; i < msg->sab_tab_len; i++)
            js_sab_dup(NULL, msg->sab_tab[i]);

        js_pipe_enqueue(ps, msg);
        msg = NULL;
    }
    for (k = 0; k < nbuf; k++)
        JS_DetachArrayBuffer(ctx, xfer[k]);
    for (k = 0; k < nport; k++)
        wd_release(rt, JS_GetOpaque(pxfer[k], js_mport_class_id), 0);
    ret = JS_UNDEFINED;
    goto done;
oom:
    JS_ThrowOutOfMemory(ctx);
done:
    if (msg)
        js_free_message(msg);
    js_free(ctx, data);
    js_free(ctx, sab_tab);
    for (k = 0; k < nbuf; k++)
        JS_FreeValue(ctx, xfer[k]);
    for (k = 0; k < nport; k++)
        JS_FreeValue(ctx, pxfer[k]);
    free(xfer);
    free(pxfer);
    return ret;
}

static JSValue wd_set_handler(JSContext* ctx, JSWorkerData* d, JSValueConst func, int is_error, JSValueConst owner)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSThreadState* ts = JS_GetRuntimeOpaque(rt);
    JSWorkerMessageHandler** slot = is_error ? &d->err_handler : &d->msg_handler;
    JSValue* dead = is_error ? &d->dead_onerror : &d->dead_onmessage;
    JSWorkerMessagePipe* pipe;
    JSWorkerMessageHandler* h;

    if (!JS_IsNull(func) && !JS_IsFunction(ctx, func))
        return JS_ThrowTypeError(ctx, is_error ? "Worker.onerror: not a function" : "Worker.onmessage: not a function");
    if (d->closed) {
        JS_FreeValue(ctx, *dead);
        *dead = JS_DupValue(ctx, func);
        return JS_UNDEFINED;
    }
    if (JS_IsNull(func)) {
        if (*slot) {
            JSWorkerMessageHandler* old = *slot;

            *slot = NULL;
            js_free_port(rt, old);
        }
        return JS_UNDEFINED;
    }
    if (!*slot) {
        if (is_error) {
            if (!d->ctl)
                return JS_ThrowTypeError(ctx, "Worker.onerror: only a Worker created by this thread reports errors");
            pipe = js_ctl_err_pipe(d->ctl);
            if (!pipe)
                return JS_ThrowOutOfMemory(ctx);
        } else {
            pipe = d->recv_pipe;
        }
        h = js_port_handler_new(ctx, pipe, is_error);
        if (!h)
            return JS_EXCEPTION;
        h->owner = JS_DupValue(ctx, owner);
        *slot = h;
    }
    h = *slot;
    JS_FreeValue(ctx, h->on_message_func);
    h->on_message_func = JS_DupValue(ctx, func);
    ts->port_gen++;
    if (atomic_load_explicit(&h->recv_pipe->pending, memory_order_acquire)) {
#ifdef _WIN32
        js_worker_pipe_kick(h->recv_pipe);
#else
        js_worker_pipe_requeue(h->recv_pipe);
#endif
    }
    return JS_UNDEFINED;
}

static JSValue wd_get_handler(JSContext* ctx, JSWorkerData* d, int is_error)
{
    JSWorkerMessageHandler* h = is_error ? d->err_handler : d->msg_handler;

    if (d->closed)
        return JS_DupValue(ctx, is_error ? d->dead_onerror : d->dead_onmessage);
    return h ? JS_DupValue(ctx, h->on_message_func) : JS_NULL;
}

JSValue js_worker_set_onmessage(JSContext* ctx, JSValueConst this_val,
    JSValueConst func)
{
    JSWorkerData* worker = wd_get(ctx, this_val);
    return worker ? wd_set_handler(ctx, worker, func, 0, JS_GetOpaque(this_val, js_mport_class_id) ? this_val : JS_UNDEFINED) : JS_EXCEPTION;
}

JSValue js_worker_get_onmessage(JSContext* ctx, JSValueConst this_val)
{
    JSWorkerData* worker = wd_get(ctx, this_val);
    return worker ? wd_get_handler(ctx, worker, 0) : JS_EXCEPTION;
}

static JSValue js_worker_set_onerror(JSContext* ctx, JSValueConst this_val, JSValueConst func)
{
    JSWorkerData* worker = JS_GetOpaque2(ctx, this_val, js_worker_class_id);
    return worker ? wd_set_handler(ctx, worker, func, 1, JS_UNDEFINED) : JS_EXCEPTION;
}

static JSValue js_worker_get_onerror(JSContext* ctx, JSValueConst this_val)
{
    JSWorkerData* worker = JS_GetOpaque2(ctx, this_val, js_worker_class_id);
    return worker ? wd_get_handler(ctx, worker, 1) : JS_EXCEPTION;
}

static JSValue js_worker_terminate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSWorkerData* worker = JS_GetOpaque2(ctx, this_val, js_worker_class_id);

    (void)argc;
    (void)argv;
    if (!worker)
        return JS_EXCEPTION;
    if (!worker->ctl)
        return JS_ThrowTypeError(ctx, "Worker.terminate: only a Worker created by this thread can be terminated");
    wd_release(JS_GetRuntime(ctx), worker, 1);
    return JS_UNDEFINED;
}

static JSValue js_mport_new(JSContext* ctx, JSWorkerMessagePipe* recv, JSWorkerMessagePipe* send)
{
    JSValue obj = JS_NewObjectClass(ctx, (int)js_mport_class_id);
    JSWorkerData* d;

    if (JS_IsException(obj))
        return obj;
    d = wd_alloc(ctx);
    if (!d) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    d->recv_pipe = recv;
    d->send_pipe = send;
    JS_SetOpaque(obj, d);
    return obj;
}

static JSValue js_mport_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSWorkerData* d = JS_GetOpaque2(ctx, this_val, js_mport_class_id);

    (void)argc;
    (void)argv;
    if (!d)
        return JS_EXCEPTION;
    wd_release(JS_GetRuntime(ctx), d, 0);
    return JS_UNDEFINED;
}

static JSValue js_mport_start(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return JS_GetOpaque2(ctx, this_val, js_mport_class_id) ? JS_UNDEFINED : JS_EXCEPTION;
}

static JSValue js_mport_illegal(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "Illegal constructor");
}

static JSValue js_msgchannel_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    JSWorkerMessagePipe *a, *b;
    JSWorkerData *d1, *d2;
    JSValue proto, obj = JS_EXCEPTION, p1, p2;

    (void)argc;
    (void)argv;
    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "Constructor MessageChannel requires 'new'");
    proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto))
        return proto;
    p1 = js_mport_new(ctx, NULL, NULL);
    p2 = JS_IsException(p1) ? JS_EXCEPTION : js_mport_new(ctx, NULL, NULL);
    if (JS_IsException(p2)) {
        JS_FreeValue(ctx, p1);
        JS_FreeValue(ctx, proto);
        return JS_EXCEPTION;
    }
    a = js_new_message_pipe();
    b = a ? js_new_message_pipe() : NULL;
    if (!b) {
        js_free_message_pipe(a);
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    d1 = JS_GetOpaque(p1, js_mport_class_id);
    d2 = JS_GetOpaque(p2, js_mport_class_id);
    d1->recv_pipe = js_dup_message_pipe(a);
    d1->send_pipe = js_dup_message_pipe(b);
    d2->recv_pipe = b;
    d2->send_pipe = a;
    obj = JS_NewObjectProto(ctx, proto);
    if (JS_IsException(obj))
        goto done;
    if (JS_DefinePropertyValueStr(ctx, obj, "port1", JS_DupValue(ctx, p1), JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "port2", JS_DupValue(ctx, p2), JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE) < 0) {
        JS_FreeValue(ctx, obj);
        obj = JS_EXCEPTION;
    }
done:
    JS_FreeValue(ctx, p1);
    JS_FreeValue(ctx, p2);
    JS_FreeValue(ctx, proto);
    return obj;
}

typedef struct {
    JSValueConst arr;
    uint32_t n;
} PortCb;

static JSValue js_port_cb(JSContext* ctx, void* opaque, uint32_t idx)
{
    PortCb* c = opaque;

    if (idx >= c->n)
        return JS_ThrowRangeError(ctx, "invalid transferred port index");
    return JS_GetPropertyUint32(ctx, c->arr, idx);
}

// Drops a caught exception; an uncatchable one (an interrupt) stays pending so it keeps unwinding
static void js_drop_catchable(JSContext* ctx)
{
    if (!JS_HasUncatchableException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
}

static void err_prop_str(JSContext* ctx, JSValueConst exc, JSValueConst info, const char* name)
{
    JSValue v = JS_GetPropertyStr(ctx, exc, name), s;

    if (JS_IsException(v)) {
        js_drop_catchable(ctx);
        return;
    }
    if (JS_IsUndefined(v))
        return;
    s = JS_ToString(ctx, v);
    JS_FreeValue(ctx, v);
    if (JS_IsException(s)) {
        js_drop_catchable(ctx);
        return;
    }
    JS_DefinePropertyValueStr(ctx, info, name, s, JS_PROP_C_W_E);
}

static void err_prop_num(JSContext* ctx, JSValueConst exc, JSValueConst info, const char* name)
{
    JSValue v = JS_GetPropertyStr(ctx, exc, name);
    double d;

    if (JS_IsException(v)) {
        js_drop_catchable(ctx);
        return;
    }
    if (JS_IsNumber(v) && JS_ToFloat64(ctx, &d, v) == 0)
        JS_DefinePropertyValueStr(ctx, info, name, JS_NewFloat64(ctx, d), JS_PROP_C_W_E);
    JS_FreeValue(ctx, v);
}

// Posts an uncaught error to the parent when it listens; 1 = consumed (posted or this worker is being terminated)
int js_worker_report_error(JSContext* ctx, JSValueConst exc)
{
    JSThreadState* ts = JS_GetRuntimeOpaque(JS_GetRuntime(ctx));
    JSWorkerMessagePipe* ep;
    JSValue info, m;
    uint8_t* buf;
    size_t len = 0;
    int rc;

    if (!ts || !ts->wctl)
        return 0;
    if (atomic_load_explicit(&ts->wctl->terminated, memory_order_acquire))
        return 1;
    ep = atomic_load_explicit(&ts->wctl->err_pipe, memory_order_acquire);
    if (!ep)
        return 0;
    info = JS_NewObject(ctx);
    if (JS_IsException(info)) {
        js_drop_catchable(ctx);
        return 0;
    }
    err_prop_str(ctx, exc, info, "message");
    err_prop_str(ctx, exc, info, "name");
    err_prop_str(ctx, exc, info, "stack");
    err_prop_str(ctx, exc, info, "fileName");
    err_prop_num(ctx, exc, info, "lineNumber");
    err_prop_num(ctx, exc, info, "columnNumber");
    m = JS_GetPropertyStr(ctx, info, "message");
    if (JS_IsException(m)) {
        js_drop_catchable(ctx);
        m = JS_UNDEFINED;
    }
    if (JS_IsUndefined(m)) {
        JSValue s = JS_ToString(ctx, exc);
        if (JS_IsException(s))
            js_drop_catchable(ctx);
        else
            JS_DefinePropertyValueStr(ctx, info, "message", s, JS_PROP_C_W_E);
    }
    JS_FreeValue(ctx, m);
    buf = JS_WriteObject(ctx, &len, info, 0);
    JS_FreeValue(ctx, info);
    if (!buf) {
        js_drop_catchable(ctx);
        return 0;
    }
    rc = js_pipe_push(ep, buf, len, NULL, 0);
    js_free(ctx, buf);
    return rc == 0;
}

static JSValue js_error_prevent(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv,
    int magic, JSValueConst* fdata)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    if (JS_SetPropertyStr(ctx, fdata[0], "defaultPrevented", JS_TRUE) < 0)
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

static void err_copy(JSContext* ctx, JSValueConst from, JSValueConst to, const char* name, int flags)
{
    JSValue v = JS_GetPropertyStr(ctx, from, name);

    if (JS_IsUndefined(v) || JS_IsException(v)) {
        if (JS_IsException(v))
            js_drop_catchable(ctx);
        return;
    }
    JS_DefinePropertyValueStr(ctx, to, name, v, flags);
}

// Copies info[from] to ev[to] when it is a string (num 0) or a number (num 1), else a default
static void err_field(JSContext* ctx, JSValueConst info, JSValueConst ev, const char* from, const char* to, int num)
{
    JSValue v = JS_GetPropertyStr(ctx, info, from);

    if (JS_IsException(v)) {
        js_drop_catchable(ctx);
        v = JS_UNDEFINED;
    }
    if (!(num ? JS_IsNumber(v) : JS_IsString(v))) {
        JS_FreeValue(ctx, v);
        v = num ? JS_NewInt32(ctx, 0) : JS_NewString(ctx, "");
    }
    JS_DefinePropertyValueStr(ctx, ev, to, v, JS_PROP_C_W_E);
}

// Consumes info (the posted report); returns the ErrorEvent-like object
static JSValue js_error_event(JSContext* ctx, JSValue info)
{
    JSValue ev = JS_NewObject(ctx), err = JS_UNDEFINED, fn;
    static const char* const names[] = { "message", "name", "stack" };
    size_t i;

    if (!JS_IsObject(info)) {
        JS_FreeValue(ctx, info);
        JS_FreeValue(ctx, ev);
        return JS_ThrowTypeError(ctx, "malformed worker error report");
    }
    if (JS_IsException(ev)) {
        JS_FreeValue(ctx, info);
        return ev;
    }
    err = JS_NewError(ctx);
    if (JS_IsException(err))
        goto fail;
    for (i = 0; i < countof(names); i++)
        err_copy(ctx, info, err, names[i], JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_DefinePropertyValueStr(ctx, ev, "type", JS_NewString(ctx, "error"), JS_PROP_C_W_E);
    err_field(ctx, info, ev, "message", "message", 0);
    err_field(ctx, info, ev, "fileName", "filename", 0);
    err_field(ctx, info, ev, "lineNumber", "lineno", 1);
    err_field(ctx, info, ev, "columnNumber", "colno", 1);
    JS_DefinePropertyValueStr(ctx, ev, "error", err, JS_PROP_C_W_E);
    err = JS_UNDEFINED;
    JS_DefinePropertyValueStr(ctx, ev, "defaultPrevented", JS_FALSE, JS_PROP_C_W_E);
    fn = JS_NewCFunctionData(ctx, js_error_prevent, 0, 0, 1, (JSValueConst*)&ev);
    if (JS_IsException(fn))
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, ev, "preventDefault", fn, JS_PROP_C_W_E) < 0)
        goto fail;
    JS_FreeValue(ctx, info);
    return ev;
fail:
    JS_FreeValue(ctx, err);
    JS_FreeValue(ctx, ev);
    JS_FreeValue(ctx, info);
    return JS_EXCEPTION;
}

// Delivers one dequeued message to the handler's function and frees msg; the handler may be freed by the callback
int js_worker_dispatch(JSContext* ctx, JSWorkerMessageHandler* port, JSWorkerMessage* msg)
{
    JSValue func = JS_DupValue(ctx, port->on_message_func);
    int is_error = port->is_error, prevented;
    JSValue parr = JS_UNDEFINED, data, ev = JS_EXCEPTION, retval;
    PortCb cb;
    size_t i;

    if (!is_error || msg->nports > 0) {
        parr = JS_NewArray(ctx);
        if (JS_IsException(parr))
            goto fail;
    }
    if (msg->prim_tag != JS_WMSG_SERIALIZED) {
        switch (msg->prim_tag) {
        case JS_WMSG_INT:
            data = JS_NewInt32(ctx, (int32_t)(uint32_t)msg->prim_bits);
            break;
        case JS_WMSG_UNDEFINED:
            data = JS_UNDEFINED;
            break;
        case JS_WMSG_NULL:
            data = JS_NULL;
            break;
        case JS_WMSG_BOOL:
            data = JS_NewBool(ctx, (int)msg->prim_bits);
            break;
        case JS_WMSG_FLOAT64: {
            double dv;
            memcpy(&dv, &msg->prim_bits, sizeof(dv));
            data = JS_NewFloat64(ctx, dv);
            break;
        }
        default:
            data = JS_UNDEFINED;
            break;
        }
        dyn_wmsg_free(msg);
        msg = NULL;
    } else {
        for (i = 0; i < msg->nports; i++) {
            JSValue p = js_mport_new(ctx, msg->ports[2 * i], msg->ports[2 * i + 1]);
            if (JS_IsException(p))
                goto fail;
            msg->ports[2 * i] = msg->ports[2 * i + 1] = NULL;
            if (JS_SetPropertyUint32(ctx, parr, (uint32_t)i, p) < 0)
                goto fail;
        }
        cb.arr = parr;
        cb.n = (uint32_t)msg->nports;
        data = JS_ReadObject2(ctx, msg->data, msg->data_len,
            JS_READ_OBJ_SAB | JS_READ_OBJ_REFERENCE, js_port_cb, &cb);
        js_free_message(msg);
        msg = NULL;
        if (!JS_IsException(data) && JS_IsObject(data))
            data = js_streams_transfer_revive(ctx, data);
        if (JS_IsException(data))
            goto fail;
    }
    if (is_error) {
        ev = js_error_event(ctx, data);
    } else {
        JSThreadState* ts = JS_GetRuntimeOpaque(JS_GetRuntime(ctx));
        if (likely(ts != NULL)) {
            JSAtom atoms[2];
            JSValue vals[2];
            if (unlikely(ts->atom_data == JS_ATOM_NULL))
                ts->atom_data = JS_NewAtom(ctx, "data");
            if (unlikely(ts->atom_ports == JS_ATOM_NULL))
                ts->atom_ports = JS_NewAtom(ctx, "ports");
            if (unlikely(ts->atom_data == JS_ATOM_NULL || ts->atom_ports == JS_ATOM_NULL)) {
                JS_FreeValue(ctx, data);
                goto fail;
            }
            atoms[0] = JS_DupAtom(ctx, ts->atom_data);
            atoms[1] = JS_DupAtom(ctx, ts->atom_ports);
            vals[0] = data;
            vals[1] = parr;
            parr = JS_UNDEFINED;
            ev = JS_NewObjectFromProps(ctx, &ts->msg_ev_shape, 2, atoms, vals);
        } else {
            ev = JS_NewObject(ctx);
            if (JS_IsException(ev)) {
                JS_FreeValue(ctx, data);
                goto fail;
            }
            JS_DefinePropertyValueStr(ctx, ev, "data", data, JS_PROP_C_W_E);
            JS_DefinePropertyValueStr(ctx, ev, "ports", parr, JS_PROP_C_W_E);
            parr = JS_UNDEFINED;
        }
    }
    if (JS_IsException(ev))
        goto fail;
    retval = JS_Call(ctx, func, JS_UNDEFINED, 1, (JSValueConst*)&ev);
    if (JS_IsException(retval)) {
        JS_FreeValue(ctx, ev);
        goto fail_nomsg;
    }
    JS_FreeValue(ctx, retval);
    if (is_error) {
        JSValue dp = JS_GetPropertyStr(ctx, ev, "defaultPrevented");
        if (JS_IsException(dp)) {
            js_drop_catchable(ctx);
            prevented = 0;
        } else {
            prevented = JS_ToBool(ctx, dp) > 0;
        }
        JS_FreeValue(ctx, dp);
        if (!prevented) {
            JSValue err = JS_GetPropertyStr(ctx, ev, "error");
            if (JS_IsException(err)) {
                js_drop_catchable(ctx);
            } else {
                fprintf(stderr, "Uncaught error in worker: ");
                js_std_dump_error1(ctx, err);
                JS_FreeValue(ctx, err);
            }
        }
    }
    JS_FreeValue(ctx, ev);
    JS_FreeValue(ctx, func);
    JS_FreeValue(ctx, parr);
    return 1;
fail:
    if (msg)
        js_free_message(msg);
fail_nomsg:
    JS_FreeValue(ctx, func);
    JS_FreeValue(ctx, parr);
    js_std_dump_error(ctx);
    return 1;
}

// One end of a stream port: owns one ref on each pipe and the handler; js_stream_port_release runs once
typedef struct {
    JSWorkerMessagePipe* recv_pipe;
    JSWorkerMessagePipe* send_pipe;
    JSWorkerMessageHandler* handler;
    // gone: owned message pushed to the peer when the end is released with send_gone; freed by dyn_wmsg_free
    uint8_t* gone;
    size_t gone_len;
    // closed: set first by js_stream_port_release; afterwards recv_pipe, send_pipe and handler are NULL
    int closed;
} JSStreamPort;

typedef struct JSStreamPortSlot {
    struct JSStreamPortSlot* next;
    uint64_t id;
    JSWorkerMessagePipe* recv_pipe;
    JSWorkerMessagePipe* send_pipe;
} JSStreamPortSlot;

static JSClassID js_stream_port_class_id;
static pthread_mutex_t js_stream_port_mutex = PTHREAD_MUTEX_INITIALIZER;
static JSStreamPortSlot* js_stream_port_slots;
static uint64_t js_stream_port_next_id = 1;

static int js_pipe_push(JSWorkerMessagePipe* ps, const uint8_t* data, size_t len,
    uint8_t** sab_tab, size_t sab_tab_len)
{
    JSWorkerMessage* msg;
    size_t i;

    if (len > SIZE_MAX - sizeof(*msg) - 1)
        return -1;
    msg = dyn_wmsg_malloc(sizeof(*msg) + (len ? len : 1));
    if (!msg)
        return -1;
    memset(msg, 0, sizeof(*msg));
    msg->data = (uint8_t*)(msg + 1);
    if (len)
        memcpy(msg->data, data, len);
    msg->data_len = len;
    msg->q_bytes = len;
    if (sab_tab_len > 0) {
        msg->sab_tab = dyn_wmsg_malloc(sizeof(msg->sab_tab[0]) * sab_tab_len);
        if (!msg->sab_tab) {
            dyn_wmsg_free(msg);
            return -1;
        }
        memcpy(msg->sab_tab, sab_tab, sizeof(msg->sab_tab[0]) * sab_tab_len);
        msg->sab_tab_len = sab_tab_len;
        for (i = 0; i < sab_tab_len; i++)
            js_sab_dup(NULL, msg->sab_tab[i]);
    }
    atomic_fetch_add_explicit(&ps->queued_bytes, msg->q_bytes, memory_order_relaxed);
    js_pipe_enqueue(ps, msg);
    return 0;
}

static void js_stream_port_release(JSRuntime* rt, JSStreamPort* p, int send_gone)
{
    if (p->closed)
        return;
    p->closed = 1;
    if (send_gone && p->gone)
        js_pipe_push(p->send_pipe, p->gone, p->gone_len, NULL, 0);
    js_free_port(rt, p->handler);
    p->handler = NULL;
    js_free_message_pipe(p->recv_pipe);
    js_free_message_pipe(p->send_pipe);
    p->recv_pipe = p->send_pipe = NULL;
    dyn_wmsg_free(p->gone);
    p->gone = NULL;
}

static void js_stream_port_finalizer(JSRuntime* rt, JSValue val)
{
    JSStreamPort* p = JS_GetOpaque(val, js_stream_port_class_id);
    if (p) {
        js_stream_port_release(rt, p, 1);
        js_free_rt(rt, p);
    }
}

static void js_stream_port_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    JSStreamPort* p = JS_GetOpaque(val, js_stream_port_class_id);
    if (p && p->handler)
        JS_MarkValue(rt, p->handler->on_message_func, mark_func);
}

static const JSClassDef js_stream_port_class = {
    "StreamPort",
    .finalizer = js_stream_port_finalizer,
    .gc_mark = js_stream_port_mark,
};

static JSStreamPort* js_stream_port_of(JSContext* ctx, JSValueConst obj)
{
    JSStreamPort* p = JS_GetOpaque2(ctx, obj, js_stream_port_class_id);
    if (p && p->closed) {
        JS_ThrowTypeError(ctx, "StreamPort: closed");
        return NULL;
    }
    return p;
}

static JSValue js_stream_port_new(JSContext* ctx, JSWorkerMessagePipe* recv_pipe,
    JSWorkerMessagePipe* send_pipe)
{
    JSValue obj, gone, v;
    JSStreamPort* p;
    uint8_t* bytes;
    size_t len = 0;

    obj = JS_NewObjectClass(ctx, js_stream_port_class_id);
    if (JS_IsException(obj))
        return obj;
    p = js_mallocz(ctx, sizeof(*p));
    if (!p) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    p->recv_pipe = recv_pipe;
    p->send_pipe = send_pipe;
    JS_SetOpaque(obj, p);
    gone = JS_NewObject(ctx);
    v = JS_NewObject(ctx);
    if (JS_IsException(gone) || JS_IsException(v)) {
        JS_FreeValue(ctx, gone);
        JS_FreeValue(ctx, v);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    JS_SetPropertyStr(ctx, v, "@@dyna.streams.error", JS_NewString(ctx, "TypeError"));
    JS_SetPropertyStr(ctx, v, "message", JS_NewString(ctx, "the other side of a transferred stream went away"));
    JS_SetPropertyStr(ctx, gone, "type", JS_NewString(ctx, "error"));
    JS_SetPropertyStr(ctx, gone, "value", v);
    bytes = JS_WriteObject(ctx, &len, gone, 0);
    JS_FreeValue(ctx, gone);
    if (!bytes) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    p->gone = dyn_wmsg_malloc(len);
    if (!p->gone) {
        js_free(ctx, bytes);
        JS_FreeValue(ctx, obj);
        return JS_ThrowOutOfMemory(ctx);
    }
    memcpy(p->gone, bytes, len);
    p->gone_len = len;
    js_free(ctx, bytes);
    return obj;
}

static JSValue js_stream_port_pair(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSWorkerMessagePipe *a, *b;
    JSStreamPortSlot* slot;
    JSValue port, arr;
    uint64_t id;

    (void)this_val;
    (void)argc;
    (void)argv;
    a = js_new_message_pipe();
    b = a ? js_new_message_pipe() : NULL;
    slot = b ? calloc(1, sizeof(*slot)) : NULL;
    if (!slot) {
        js_free_message_pipe(a);
        js_free_message_pipe(b);
        return JS_ThrowOutOfMemory(ctx);
    }
    port = js_stream_port_new(ctx, b, a);
    if (JS_IsException(port)) {
        free(slot);
        return port;
    }
    pthread_mutex_lock(&js_stream_port_mutex);
    id = js_stream_port_next_id++;
    slot->id = id;
    slot->recv_pipe = js_dup_message_pipe(a);
    slot->send_pipe = js_dup_message_pipe(b);
    slot->next = js_stream_port_slots;
    js_stream_port_slots = slot;
    pthread_mutex_unlock(&js_stream_port_mutex);
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        JS_FreeValue(ctx, port);
        return arr;
    }
    JS_SetPropertyUint32(ctx, arr, 0, port);
    JS_SetPropertyUint32(ctx, arr, 1, JS_NewFloat64(ctx, (double)id));
    return arr;
}

static JSValue js_stream_port_claim(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSStreamPortSlot **pp, *slot = NULL;
    double d;
    uint64_t id;
    JSValue port;

    (void)this_val;
    if (argc < 1 || JS_ToFloat64(ctx, &d, argv[0]) < 0)
        return JS_EXCEPTION;
    id = (uint64_t)d;
    pthread_mutex_lock(&js_stream_port_mutex);
    for (pp = &js_stream_port_slots; *pp; pp = &(*pp)->next) {
        if ((*pp)->id == id) {
            slot = *pp;
            *pp = slot->next;
            break;
        }
    }
    pthread_mutex_unlock(&js_stream_port_mutex);
    if (!slot)
        return JS_ThrowTypeError(ctx, "transferred stream %.0f was already claimed or never existed", d);
    port = js_stream_port_new(ctx, slot->recv_pipe, slot->send_pipe);
    if (JS_IsException(port)) {
        js_free_message_pipe(slot->recv_pipe);
        js_free_message_pipe(slot->send_pipe);
    }
    free(slot);
    return port;
}

static JSValue js_stream_port_post(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSStreamPort* p = js_stream_port_of(ctx, this_val);
    uint8_t* data;
    uint8_t** sab_tab = NULL;
    size_t len = 0, sab_len = 0;
    int rc;

    if (!p)
        return JS_EXCEPTION;
    data = JS_WriteObject2(ctx, &len, argc > 0 ? argv[0] : JS_UNDEFINED,
        JS_WRITE_OBJ_SAB | JS_WRITE_OBJ_REFERENCE, &sab_tab, &sab_len);
    if (!data)
        return JS_EXCEPTION;
    rc = js_pipe_push(p->send_pipe, data, len, sab_tab, sab_len);
    js_free(ctx, data);
    js_free(ctx, sab_tab);
    if (rc < 0)
        return JS_ThrowOutOfMemory(ctx);
    return JS_UNDEFINED;
}

static JSValue js_stream_port_listen(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSThreadState* ts = JS_GetRuntimeOpaque(rt);
    JSStreamPort* p = js_stream_port_of(ctx, this_val);
    JSValueConst fn = argc > 0 ? argv[0] : JS_NULL;

    if (!p)
        return JS_EXCEPTION;
    if (JS_IsNull(fn) || JS_IsUndefined(fn)) {
        js_free_port(rt, p->handler);
        p->handler = NULL;
        return JS_UNDEFINED;
    }
    if (!JS_IsFunction(ctx, fn))
        return JS_ThrowTypeError(ctx, "StreamPort.listen: not a function");
    if (!ts)
        return JS_ThrowInternalError(ctx, "StreamPort.listen: no event loop in this runtime");
    if (!p->handler) {
        p->handler = js_port_handler_new(ctx, p->recv_pipe, 0);
        if (!p->handler)
            return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, p->handler->on_message_func);
    p->handler->on_message_func = JS_DupValue(ctx, fn);
    ts->port_gen++;
    if (atomic_load_explicit(&p->handler->recv_pipe->pending, memory_order_acquire)) {
#ifdef _WIN32
        js_worker_pipe_kick(p->handler->recv_pipe);
#else
        js_worker_pipe_requeue(p->handler->recv_pipe);
#endif
    }
    return JS_UNDEFINED;
}

static JSValue js_stream_port_close(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSStreamPort* p = JS_GetOpaque2(ctx, this_val, js_stream_port_class_id);

    (void)argc;
    (void)argv;
    if (!p)
        return JS_EXCEPTION;
    js_stream_port_release(JS_GetRuntime(ctx), p, 0);
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry js_stream_port_proto_funcs[] = {
    JS_CFUNC_DEF("post", 1, js_stream_port_post),
    JS_CFUNC_DEF("listen", 1, js_stream_port_listen),
    JS_CFUNC_DEF("close", 0, js_stream_port_close),
};

int js_stream_port_natives(JSContext* ctx, JSValueConst natives)
{
    JSValue proto;

    if (dyn_class_ensure(ctx, &js_stream_port_class_id, &js_stream_port_class) < 0)
        return -1;
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, js_stream_port_proto_funcs,
            countof(js_stream_port_proto_funcs))
        < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, js_stream_port_class_id, proto);
    if (JS_DefinePropertyValueStr(ctx, natives, "portPair",
            JS_NewCFunction(ctx, js_stream_port_pair, "portPair", 0), JS_PROP_C_W_E) < 0)
        return -1;
    if (JS_DefinePropertyValueStr(ctx, natives, "portClaim",
            JS_NewCFunction(ctx, js_stream_port_claim, "portClaim", 1), JS_PROP_C_W_E) < 0)
        return -1;
    return 0;
}
#endif

void js_std_set_worker_new_context_func(JSContext* (*func)(JSRuntime* rt))
{
#ifdef USE_WORKER
    js_worker_new_context_func = func;
#endif
}

int js_std_interrupt_handler(JSRuntime* rt, void* opaque)
{
    (void)rt;
    (void)opaque;
    return !js_std_deadline_held && js_std_deadline_hit();
}

void js_std_apply_budgets(JSRuntime* rt)
{
    if (!rt)
        return;
    if (js_std_exec_deadline_ms)
        JS_SetInterruptHandler(rt, js_std_interrupt_handler, NULL);
}

#ifdef USE_WORKER
static JSClassID js_worker_holder_id;

static const JSClassDef js_worker_class = {
    "Worker",
    .finalizer = js_worker_finalizer,
    .gc_mark = js_worker_mark,
};

static const JSClassDef js_mport_class = {
    "MessagePort",
    .finalizer = js_mport_finalizer,
    .gc_mark = js_mport_mark,
};

static const JSClassDef js_worker_holder_class = { "WorkerHolder" };

static const JSCFunctionListEntry js_worker_proto_funcs[] = {
    JS_CFUNC_DEF("postMessage", 2, js_worker_postMessage),
    JS_CFUNC_DEF("terminate", 0, js_worker_terminate),
    JS_CGETSET_DEF("onmessage", js_worker_get_onmessage, js_worker_set_onmessage),
    JS_CGETSET_DEF("onerror", js_worker_get_onerror, js_worker_set_onerror),
};

static const JSCFunctionListEntry js_mport_proto_funcs[] = {
    JS_CFUNC_DEF("postMessage", 2, js_worker_postMessage),
    JS_CFUNC_DEF("start", 0, js_mport_start),
    JS_CFUNC_DEF("close", 0, js_mport_close),
    JS_CGETSET_DEF("onmessage", js_worker_get_onmessage, js_worker_set_onmessage),
};

JSValue js_worker_constructor(JSContext* ctx)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSThreadState* ts = JS_GetRuntimeOpaque(rt);
    JSValue holder, proto, ctor;

    if (dyn_class_ensure(ctx, &js_worker_class_id, &js_worker_class) < 0
        || dyn_class_ensure(ctx, &js_worker_holder_id, &js_worker_holder_class) < 0)
        return JS_EXCEPTION;
    holder = JS_GetClassProto(ctx, js_worker_holder_id);
    if (JS_IsObject(holder)) {
        ctor = JS_GetPropertyStr(ctx, holder, "ctor");
        JS_FreeValue(ctx, holder);
        return ctor;
    }
    JS_FreeValue(ctx, holder);
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return proto;
    if (JS_SetPropertyFunctionList(ctx, proto, js_worker_proto_funcs, countof(js_worker_proto_funcs)) < 0) {
        JS_FreeValue(ctx, proto);
        return JS_EXCEPTION;
    }
    ctor = JS_NewCFunction2(ctx, js_worker_ctor, "Worker", 1, JS_CFUNC_constructor, 0);
    if (JS_IsException(ctor)) {
        JS_FreeValue(ctx, proto);
        return ctor;
    }
    if (JS_SetConstructor(ctx, ctor, proto) < 0) {
        JS_FreeValue(ctx, ctor);
        JS_FreeValue(ctx, proto);
        return JS_EXCEPTION;
    }
    JS_SetClassProto(ctx, js_worker_class_id, proto);
    {
        JSValue par = ts && ts->recv_pipe && ts->send_pipe ? js_worker_ctor_internal(ctx, JS_UNDEFINED, ts->recv_pipe, ts->send_pipe) : JS_NULL;
        if (JS_IsException(par) || JS_DefinePropertyValueStr(ctx, ctor, "parent", par, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, ctor);
            return JS_EXCEPTION;
        }
    }
    holder = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(holder)) {
        JS_FreeValue(ctx, ctor);
        return holder;
    }
    if (JS_SetPropertyStr(ctx, holder, "ctor", JS_DupValue(ctx, ctor)) < 0) {
        JS_FreeValue(ctx, holder);
        JS_FreeValue(ctx, ctor);
        return JS_EXCEPTION;
    }
    JS_SetClassProto(ctx, js_worker_holder_id, holder);
    return ctor;
}

int js_worker_install_ports(JSContext* ctx, JSValueConst global_obj)
{
    JSValue proto, ctor, chproto, chctor;

    if (dyn_class_ensure(ctx, &js_mport_class_id, &js_mport_class) < 0)
        return -1;
    proto = JS_GetClassProto(ctx, js_mport_class_id);
    if (JS_IsObject(proto)) {
        JS_FreeValue(ctx, proto);
        return 0;
    }
    JS_FreeValue(ctx, proto);
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    ctor = JS_NewCFunction2(ctx, js_mport_illegal, "MessagePort", 0, JS_CFUNC_constructor, 0);
    if (JS_IsException(ctor) || JS_SetPropertyFunctionList(ctx, proto, js_mport_proto_funcs, countof(js_mport_proto_funcs)) < 0
        || JS_SetConstructor(ctx, ctor, proto) < 0) {
        JS_FreeValue(ctx, ctor);
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, js_mport_class_id, proto);
    if (JS_DefinePropertyValueStr(ctx, global_obj, "MessagePort", ctor, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0)
        return -1;
    chproto = JS_NewObject(ctx);
    chctor = JS_IsException(chproto) ? JS_EXCEPTION : JS_NewCFunction2(ctx, js_msgchannel_ctor, "MessageChannel", 0, JS_CFUNC_constructor, 0);
    if (JS_IsException(chctor) || JS_SetConstructor(ctx, chctor, chproto) < 0) {
        JS_FreeValue(ctx, chctor);
        JS_FreeValue(ctx, chproto);
        return -1;
    }
    JS_FreeValue(ctx, chproto);
    if (JS_DefinePropertyValueStr(ctx, global_obj, "MessageChannel", chctor, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0)
        return -1;
    return is_main_thread(JS_GetRuntime(ctx)) ? js_worker_pool_install(ctx, global_obj) : 0;
}
#endif

#ifndef USE_WORKER
int js_worker_report_error(JSContext* ctx, JSValueConst exc)
{
    (void)ctx;
    (void)exc;
    return 0;
}
#endif

#include "http-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_HTTP)

#define DYN_SSE_DEFAULT_MAX_EVENT (1024 * 1024)
#define DYN_SSE_MIN_EVENT 64
#define DYN_SSE_MAX_EVENT (16 * 1024 * 1024)

#define DYN_ES_CONNECTING 0
#define DYN_ES_OPEN 1
#define DYN_ES_CLOSED 2
#define DYN_ES_DEFAULT_RETRY_MS 3000
#define DYN_ES_MAX_RETRY_MS 3600000
#define DYN_ES_DEFAULT_MAX_RETRIES_GET 5

JSClassID dyn_sse_parser_class_id;
JSClassID dyn_es_class_id;
static JSClassID dyn_es_iter_class_id;

static int sse_set_prop(JSContext* ctx, JSValueConst obj, const char* key, JSValue val)
{
    if (JS_IsException(val))
        return -1;
    return JS_SetPropertyStr(ctx, obj, key, val) < 0 ? -1 : 0;
}

static JSValue sse_make_event_obj(JSContext* ctx, const httpk_sse_event_t* ev, int include_type)
{
    JSValue o = JS_NewObject(ctx);
    JSValue id_val, retry_val;
    if (JS_IsException(o))
        return JS_EXCEPTION;
    if (include_type) {
        if (sse_set_prop(ctx, o, "type", JS_NewStringLen(ctx, ev->type, ev->type_len)) < 0)
            goto fail;
    }
    if (sse_set_prop(ctx, o, "event", JS_NewStringLen(ctx, ev->type, ev->type_len)) < 0)
        goto fail;
    if (sse_set_prop(ctx, o, "data", JS_NewStringLen(ctx, ev->data, ev->data_len)) < 0)
        goto fail;
    id_val = ev->id_len > 0 ? JS_NewStringLen(ctx, ev->id, ev->id_len) : JS_NULL;
    if (sse_set_prop(ctx, o, "id", id_val) < 0)
        goto fail;
    retry_val = ev->retry_ms >= 0 ? JS_NewInt64(ctx, ev->retry_ms) : JS_NULL;
    if (sse_set_prop(ctx, o, "retry", retry_val) < 0)
        goto fail;
    if (include_type) {
        if (sse_set_prop(ctx, o, "lastEventId", JS_NewStringLen(ctx, ev->id, ev->id_len)) < 0)
            goto fail;
    }
    return o;
fail:
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

typedef struct {
    JSContext* ctx;
    JSValue arr;
    uint32_t count;
    int failed;
} dyn_sse_feed_ctx_t;

typedef struct {
    httpk_sse_t sse;
    size_t max_event;
    dyn_sse_feed_ctx_t* feed_ctx;
} dyn_sse_parser_t;

static int sse_parser_on_event(void* ud, const httpk_sse_event_t* ev)
{
    dyn_sse_parser_t* p = (dyn_sse_parser_t*)ud;
    dyn_sse_feed_ctx_t* fc = p->feed_ctx;
    JSValue o;
    if (!fc)
        return 0;
    o = sse_make_event_obj(fc->ctx, ev, 0);
    if (JS_IsException(o)) {
        fc->failed = 1;
        return 1;
    }
    if (JS_SetPropertyUint32(fc->ctx, fc->arr, fc->count++, o) < 0) {
        fc->failed = 1;
        return 1;
    }
    return 0;
}

static void dyn_sse_parser_dispose(void* native)
{
    dyn_sse_parser_t* p = (dyn_sse_parser_t*)native;
    if (!p)
        return;
    httpk_sse_free(&p->sse);
    free(p);
}

static JSValue dyn_sse_parser_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "maxEventBytes" };
    int64_t max_ev = DYN_SSE_DEFAULT_MAX_EVENT;
    dyn_sse_parser_t* p;

    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "SSEParser: must be called with new");
    if (dyn_opts_bag(ctx, argc, argv, 0, keys, (int)countof(keys), "SSEParser") < 0)
        return JS_EXCEPTION;
    if (argc > 0 && JS_IsObject(argv[0])) {
        JSValue v = JS_GetPropertyStr(ctx, argv[0], "maxEventBytes");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (dyn_arg_int_opt(ctx, v, "SSEParser", "maxEventBytes",
                DYN_SSE_MIN_EVENT, DYN_SSE_MAX_EVENT, &max_ev)
            < 0) {
            JS_FreeValue(ctx, v);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, v);
    }
    p = (dyn_sse_parser_t*)calloc(1, sizeof *p);
    if (!p)
        return JS_ThrowOutOfMemory(ctx);
    p->max_event = (size_t)max_ev;
    httpk_sse_init(&p->sse, sse_parser_on_event, p, p->max_event);
    return dyn_res_wrap(ctx, new_target, dyn_sse_parser_class_id, p, dyn_sse_parser_dispose);
}

static JSValue dyn_sse_parser_feed(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    DynResource* res = dyn_res_get(ctx, this_val, dyn_sse_parser_class_id);
    dyn_sse_parser_t* p;
    const uint8_t* data = NULL;
    size_t len = 0;
    const char* owned = NULL;
    dyn_sse_feed_ctx_t fc;
    int rc;

    if (!res)
        return JS_EXCEPTION;
    dyn_res_hold(ctx, res);
    p = (dyn_sse_parser_t*)res->native;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "SSEParser.feed: chunk is required");
    if (dyn_arg_bytes(ctx, argv[0], DYN_ARG_BYTESINPUT, "SSEParser.feed", "chunk",
            &data, &len, &owned)
        < 0)
        return JS_EXCEPTION;
    fc.ctx = ctx;
    fc.arr = JS_NewArray(ctx);
    fc.count = 0;
    fc.failed = 0;
    if (JS_IsException(fc.arr)) {
        if (owned)
            JS_FreeCString(ctx, owned);
        return JS_EXCEPTION;
    }
    p->feed_ctx = &fc;
    rc = httpk_sse_feed(&p->sse, (const char*)data, len);
    p->feed_ctx = NULL;
    if (owned)
        JS_FreeCString(ctx, owned);
    if (rc == HTTPK_SSE_E_TOO_BIG) {
        JS_FreeValue(ctx, fc.arr);
        return JS_ThrowRangeError(ctx, "SSEParser.feed: event exceeds maxEventBytes");
    }
    if (rc == HTTPK_SSE_E_OOM) {
        JS_FreeValue(ctx, fc.arr);
        return JS_ThrowOutOfMemory(ctx);
    }
    if (rc == HTTPK_SSE_E_ABORT || fc.failed) {
        JS_FreeValue(ctx, fc.arr);
        if (!fc.failed)
            return JS_ThrowTypeError(ctx, "SSEParser.feed: parser aborted; call reset()");
        return JS_EXCEPTION;
    }
    return fc.arr;
}

static JSValue dyn_sse_parser_reset(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    DynResource* res = dyn_res_get(ctx, this_val, dyn_sse_parser_class_id);
    dyn_sse_parser_t* p;
    (void)argc;
    (void)argv;
    if (!res)
        return JS_EXCEPTION;
    p = (dyn_sse_parser_t*)res->native;
    httpk_sse_free(&p->sse);
    httpk_sse_init(&p->sse, sse_parser_on_event, p, p->max_event);
    return JS_UNDEFINED;
}

static JSValue dyn_sse_parser_last_id(JSContext* ctx, JSValueConst this_val)
{
    DynResource* res = dyn_res_get(ctx, this_val, dyn_sse_parser_class_id);
    dyn_sse_parser_t* p;
    const char* s;
    size_t n = 0;
    if (!res)
        return JS_EXCEPTION;
    p = (dyn_sse_parser_t*)res->native;
    s = httpk_sse_last_id(&p->sse, &n);
    return JS_NewStringLen(ctx, s, n);
}

static const JSCFunctionListEntry dyn_sse_parser_proto[] = {
    JS_CFUNC_DEF("feed", 1, dyn_sse_parser_feed),
    JS_CFUNC_DEF("reset", 0, dyn_sse_parser_reset),
    JS_CGETSET_DEF("lastEventId", dyn_sse_parser_last_id, NULL),
};

static const JSClassDef dyn_sse_parser_class = {
    "SSEParser",
    .finalizer = dyn_res_finalizer,
};

typedef struct {
    char* type;
    JSValue fn;
} dyn_es_listener_t;

typedef struct {
    JSContext* ctx;
    char* url;
    char* method;
    char* last_id;
    size_t last_id_len;
    size_t max_event;
    int64_t retry_ms;
    int64_t max_retries;
    int64_t retries;
    int ready_state;
    uint32_t gen;
    int iter_active;
    httpk_sse_t sse;
    JSValue self_pin;
    JSValue headers;
    JSValue body;
    JSValue onopen;
    JSValue onmessage;
    JSValue onerror;
    JSValue user_signal;
    JSValue user_abort_fn;
    JSValue client;
    JSValue sresp;
    JSValue reader;
    JSValue timer_id;
    dyn_es_listener_t* listeners;
    size_t n_listeners;
    size_t cap_listeners;
    JSValue* q;
    size_t q_head;
    size_t q_len;
    size_t q_cap;
    JSValue* waiters;
    size_t w_head;
    size_t w_len;
    size_t w_cap;
    JSValue* batch;
    size_t batch_len;
    size_t batch_cap;
    int batch_oom;
} dyn_es_t;

typedef struct {
    JSValue es_obj;
} dyn_es_iter_t;

static void es_connect(JSContext* ctx, dyn_es_t* es, JSValueConst self);
static void es_close_internal(JSContext* ctx, dyn_es_t* es);
static void es_pump_read(JSContext* ctx, dyn_es_t* es, JSValueConst self);

static int es_sync_last_id(dyn_es_t* es, const char* s, size_t n)
{
    char* copy;
    if (n == es->last_id_len && (n == 0 || (es->last_id && memcmp(es->last_id, s, n) == 0)))
        return 0;
    if (n == 0) {
        free(es->last_id);
        es->last_id = NULL;
        es->last_id_len = 0;
        return 0;
    }
    copy = (char*)malloc(n + 1);
    if (!copy)
        return -1;
    memcpy(copy, s, n);
    copy[n] = '\0';
    free(es->last_id);
    es->last_id = copy;
    es->last_id_len = n;
    return 0;
}

static int es_on_sse_event(void* ud, const httpk_sse_event_t* ev)
{
    dyn_es_t* es = (dyn_es_t*)ud;
    JSValue o;
    if (es_sync_last_id(es, ev->id, ev->id_len) < 0) {
        es->batch_oom = 1;
        return 1;
    }
    if (ev->retry_ms >= 0) {
        int64_t rms = ev->retry_ms;
        if (rms > DYN_ES_MAX_RETRY_MS)
            rms = DYN_ES_MAX_RETRY_MS;
        es->retry_ms = rms;
    }
    o = sse_make_event_obj(es->ctx, ev, 1);
    if (JS_IsException(o)) {
        dyn_exc_drop(es->ctx);
        es->batch_oom = 1;
        return 1;
    }
    if (es->batch_len == es->batch_cap) {
        size_t nc = es->batch_cap ? es->batch_cap * 2 : 8;
        JSValue* nb = (JSValue*)realloc(es->batch, nc * sizeof *nb);
        if (!nb) {
            JS_FreeValue(es->ctx, o);
            es->batch_oom = 1;
            return 1;
        }
        es->batch = nb;
        es->batch_cap = nc;
    }
    es->batch[es->batch_len++] = o;
    return 0;
}

static void es_reset_parser(dyn_es_t* es)
{
    httpk_sse_free(&es->sse);
    httpk_sse_init(&es->sse, es_on_sse_event, es, es->max_event);
    if (es->last_id_len > 0 && es->last_id)
        dyn_sb_put(&es->sse.id, es->last_id, es->last_id_len);
}

static void es_clear_timer(JSContext* ctx, dyn_es_t* es)
{
    JSValue tid, g, cf, r;
    if (JS_IsUndefined(es->timer_id))
        return;
    tid = es->timer_id;
    es->timer_id = JS_UNDEFINED;
    g = JS_GetGlobalObject(ctx);
    cf = JS_GetPropertyStr(ctx, g, "clearTimeout");
    JS_FreeValue(ctx, g);
    if (JS_IsException(cf)) {
        dyn_exc_drop(ctx);
    } else if (JS_IsFunction(ctx, cf)) {
        r = JS_Call(ctx, cf, JS_UNDEFINED, 1, (JSValueConst*)&tid);
        if (JS_IsException(r))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, r);
    } else if (JS_IsException(cf)) {
        dyn_exc_drop(ctx);
    }
    JS_FreeValue(ctx, cf);
    JS_FreeValue(ctx, tid);
}

static void es_close_sresp(JSContext* ctx, JSValueConst sresp)
{
    JSValue cf;
    if (!JS_IsObject(sresp))
        return;
    cf = JS_GetPropertyStr(ctx, sresp, "close");
    if (JS_IsException(cf)) {
        dyn_exc_drop(ctx);
    } else if (JS_IsFunction(ctx, cf)) {
        JSValue r = JS_Call(ctx, cf, sresp, 0, NULL);
        if (JS_IsException(r))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, r);
    } else if (JS_IsException(cf)) {
        dyn_exc_drop(ctx);
    }
    JS_FreeValue(ctx, cf);
}

static void es_abort_inflight(JSContext* ctx, dyn_es_t* es)
{
    if (!JS_IsUndefined(es->reader)) {
        JSValue rd = es->reader;
        JSValue cancel = JS_GetPropertyStr(ctx, rd, "cancel");
        es->reader = JS_UNDEFINED;
        if (JS_IsException(cancel)) {
            dyn_exc_drop(ctx);
        } else if (JS_IsFunction(ctx, cancel)) {
            JSValue pr = JS_Call(ctx, cancel, rd, 0, NULL);
            if (JS_IsException(pr))
                dyn_exc_drop(ctx);
            else if (JS_IsObject(pr))
                JS_PromiseMarkHandled(ctx, pr);
            JS_FreeValue(ctx, pr);
        } else if (JS_IsException(cancel)) {
            dyn_exc_drop(ctx);
        }
        JS_FreeValue(ctx, cancel);
        JS_FreeValue(ctx, rd);
    }
    if (!JS_IsUndefined(es->sresp)) {
        JSValue sr = es->sresp;
        es->sresp = JS_UNDEFINED;
        es_close_sresp(ctx, sr);
        JS_FreeValue(ctx, sr);
    }
    if (!JS_IsUndefined(es->client)) {
        JSValue r = dyn_http_client_disconnect(ctx, es->client, 0, NULL);
        if (JS_IsException(r))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, r);
    }
}

static void es_detach_user_signal(JSContext* ctx, dyn_es_t* es)
{
    JSValue sig, afn, rm, args[2], r;
    if (JS_IsUndefined(es->user_signal) || JS_IsUndefined(es->user_abort_fn))
        return;
    sig = es->user_signal;
    afn = es->user_abort_fn;
    es->user_signal = JS_UNDEFINED;
    es->user_abort_fn = JS_UNDEFINED;
    rm = JS_GetPropertyStr(ctx, sig, "removeEventListener");
    if (JS_IsException(rm)) {
        dyn_exc_drop(ctx);
    } else if (JS_IsFunction(ctx, rm)) {
        args[0] = JS_NewString(ctx, "abort");
        args[1] = JS_DupValue(ctx, afn);
        r = JS_Call(ctx, rm, sig, 2, (JSValueConst*)args);
        if (JS_IsException(r))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, args[0]);
        JS_FreeValue(ctx, args[1]);
    } else if (JS_IsException(rm)) {
        dyn_exc_drop(ctx);
    }
    JS_FreeValue(ctx, rm);
    JS_FreeValue(ctx, sig);
    JS_FreeValue(ctx, afn);
}

static void es_iter_end_all(JSContext* ctx, dyn_es_t* es)
{
    while (es->w_head < es->w_len) {
        JSValue pr = es->waiters[es->w_head++];
        JSValue res = JS_NewIterResult(ctx, JS_UNDEFINED, 1);
        if (!JS_IsException(res)) {
            if (JS_PromiseSettle(ctx, pr, res, 0) < 0)
                dyn_exc_drop(ctx);
            JS_FreeValue(ctx, res);
        } else {
            dyn_exc_drop(ctx);
        }
        JS_FreeValue(ctx, pr);
    }
    es->w_head = 0;
    es->w_len = 0;
}

static void es_iter_push(JSContext* ctx, dyn_es_t* es, JSValueConst ev)
{
    if (!es->iter_active)
        return;
    if (es->w_head < es->w_len) {
        JSValue pr = es->waiters[es->w_head++];
        JSValue res = JS_NewIterResult(ctx, JS_DupValue(ctx, ev), 0);
        if (es->w_head == es->w_len)
            es->w_head = es->w_len = 0;
        if (!JS_IsException(res)) {
            if (JS_PromiseSettle(ctx, pr, res, 0) < 0)
                dyn_exc_drop(ctx);
            JS_FreeValue(ctx, res);
        } else {
            dyn_exc_drop(ctx);
        }
        JS_FreeValue(ctx, pr);
        return;
    }
    if (es->q_len == es->q_cap) {
        if (es->q_head > 0) {
            size_t rem = es->q_len - es->q_head;
            if (rem > 0)
                memmove(es->q, es->q + es->q_head, rem * sizeof *es->q);
            es->q_len = rem;
            es->q_head = 0;
        }
        if (es->q_len == es->q_cap) {
            size_t nc = es->q_cap ? es->q_cap * 2 : 16;
            JSValue* nq = (JSValue*)realloc(es->q, nc * sizeof *nq);
            if (!nq)
                return;
            es->q = nq;
            es->q_cap = nc;
        }
    }
    es->q[es->q_len++] = JS_DupValue(ctx, ev);
}

static void es_dispatch(JSContext* ctx, dyn_es_t* es, JSValueConst self,
    const char* type, JSValueConst ev)
{
    JSValue handler = JS_NULL;
    JSValue* snap = NULL;
    size_t n = 0, i;

    if (strcmp(type, "open") == 0)
        handler = es->onopen;
    else if (strcmp(type, "message") == 0)
        handler = es->onmessage;
    else if (strcmp(type, "error") == 0)
        handler = es->onerror;

    if (es->n_listeners > 0) {
        snap = (JSValue*)malloc(es->n_listeners * sizeof *snap);
        if (snap) {
            for (i = 0; i < es->n_listeners; i++) {
                if (strcmp(es->listeners[i].type, type) == 0)
                    snap[n++] = JS_DupValue(ctx, es->listeners[i].fn);
            }
        }
    }
    if (JS_IsFunction(ctx, handler)) {
        JSValue h = JS_DupValue(ctx, handler);
        dyn_call_drop(ctx, h, self, 1, &ev);
        JS_FreeValue(ctx, h);
    }
    for (i = 0; i < n; i++) {
        dyn_call_drop(ctx, snap[i], self, 1, &ev);
        JS_FreeValue(ctx, snap[i]);
    }
    free(snap);
}

static void es_dispatch_error(JSContext* ctx, dyn_es_t* es, JSValueConst self,
    const char* msg, int status)
{
    JSValue ev = JS_NewObject(ctx);
    if (JS_IsException(ev)) {
        dyn_exc_drop(ctx);
        return;
    }
    sse_set_prop(ctx, ev, "type", JS_NewString(ctx, "error"));
    sse_set_prop(ctx, ev, "message", JS_NewString(ctx, msg ? msg : "connection error"));
    if (status > 0)
        sse_set_prop(ctx, ev, "status", JS_NewInt32(ctx, status));
    sse_set_prop(ctx, ev, "target", JS_DupValue(ctx, self));
    es_dispatch(ctx, es, self, "error", ev);
    JS_FreeValue(ctx, ev);
}

static void es_unpin(JSContext* ctx, dyn_es_t* es)
{
    if (!JS_IsUndefined(es->self_pin)) {
        JSValue p = es->self_pin;
        es->self_pin = JS_UNDEFINED;
        JS_FreeValue(ctx, p);
    }
}

static void es_close_client(JSContext* ctx, dyn_es_t* es)
{
    if (!JS_IsUndefined(es->client)) {
        JSValue cl = es->client;
        es->client = JS_UNDEFINED;
        es_close_sresp(ctx, cl);
        JS_FreeValue(ctx, cl);
    }
}

static void es_close_internal(JSContext* ctx, dyn_es_t* es)
{
    if (es->ready_state == DYN_ES_CLOSED)
        return;
    es->ready_state = DYN_ES_CLOSED;
    es->gen++;
    es_clear_timer(ctx, es);
    es_abort_inflight(ctx, es);
    es_close_client(ctx, es);
    es_detach_user_signal(ctx, es);
    es_iter_end_all(ctx, es);
    es_unpin(ctx, es);
}

static JSValue es_reconnect_cb(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* func_data)
{
    dyn_es_t* es = (dyn_es_t*)JS_GetOpaque(func_data[0], dyn_es_class_id);
    (void)this_val;
    (void)argc;
    (void)argv;
    if (!es || es->ready_state == DYN_ES_CLOSED || (uint32_t)magic != es->gen)
        return JS_UNDEFINED;
    JS_FreeValue(ctx, es->timer_id);
    es->timer_id = JS_UNDEFINED;
    es_connect(ctx, es, func_data[0]);
    return JS_UNDEFINED;
}

static void es_handle_failure(JSContext* ctx, dyn_es_t* es, JSValueConst self,
    const char* msg, int status, int fatal)
{
    es_abort_inflight(ctx, es);
    if (es->ready_state == DYN_ES_CLOSED)
        return;
    if (!fatal && es->retries < es->max_retries) {
        JSValue g, st, cb, args[2], tid;
        es->retries++;
        es->ready_state = DYN_ES_CONNECTING;
        es_dispatch_error(ctx, es, self, msg, status);
        if (es->ready_state == DYN_ES_CLOSED)
            return;
        es->gen++;
        cb = JS_NewCFunctionData(ctx, es_reconnect_cb, 0, (int)es->gen, 1, &self);
        if (JS_IsException(cb)) {
            dyn_exc_drop(ctx);
            es_close_internal(ctx, es);
            return;
        }
        g = JS_GetGlobalObject(ctx);
        st = JS_GetPropertyStr(ctx, g, "setTimeout");
        JS_FreeValue(ctx, g);
        if (JS_IsException(st)) {
            dyn_exc_drop(ctx);
            JS_FreeValue(ctx, cb);
            es_close_internal(ctx, es);
            return;
        }
        if (!JS_IsFunction(ctx, st)) {
            JS_FreeValue(ctx, st);
            JS_FreeValue(ctx, cb);
            es_close_internal(ctx, es);
            return;
        }
        args[0] = cb;
        args[1] = JS_NewInt64(ctx, es->retry_ms);
        tid = JS_Call(ctx, st, JS_UNDEFINED, 2, (JSValueConst*)args);
        JS_FreeValue(ctx, args[1]);
        JS_FreeValue(ctx, cb);
        JS_FreeValue(ctx, st);
        if (JS_IsException(tid)) {
            dyn_exc_drop(ctx);
            es_close_internal(ctx, es);
            return;
        }
        JS_FreeValue(ctx, es->timer_id);
        es->timer_id = tid;
        return;
    }
    es->ready_state = DYN_ES_CLOSED;
    es->gen++;
    es_clear_timer(ctx, es);
    es_close_client(ctx, es);
    es_detach_user_signal(ctx, es);
    es_dispatch_error(ctx, es, self, msg, status);
    es_iter_end_all(ctx, es);
    es_unpin(ctx, es);
}

static int es_ct_is_event_stream(const char* ct)
{
    const char* p;
    const char* e;
    size_t n;
    if (!ct)
        return 0;
    p = ct;
    while (*p == ' ' || *p == '\t')
        p++;
    e = p;
    while (*e && *e != ';')
        e++;
    while (e > p && (e[-1] == ' ' || e[-1] == '\t'))
        e--;
    n = (size_t)(e - p);
    return httpk_ci_eq(p, n, "text/event-stream");
}

static JSValue es_on_read(JSContext* ctx, JSValueConst data, int magic,
    int is_reject, JSValueConst arg)
{
    dyn_es_t* es = (dyn_es_t*)JS_GetOpaque(data, dyn_es_class_id);
    JSValue done_v, val_v;
    int done;

    if (!es || es->ready_state == DYN_ES_CLOSED || (uint32_t)magic != es->gen)
        return JS_UNDEFINED;
    if (is_reject) {
        const char* why = NULL;
        JSValue mv = JS_IsObject(arg) ? JS_GetPropertyStr(ctx, arg, "message") : JS_UNDEFINED;
        if (JS_IsException(mv))
            dyn_exc_drop(ctx);
        else if (JS_IsString(mv))
            why = JS_ToCString(ctx, mv);
        es_handle_failure(ctx, es, data, why ? why : "stream read failed", 0, 0);
        if (why)
            JS_FreeCString(ctx, why);
        JS_FreeValue(ctx, mv);
        return JS_UNDEFINED;
    }
    done_v = JS_GetPropertyStr(ctx, arg, "done");
    if (JS_IsException(done_v)) {
        dyn_exc_drop(ctx);
        es_handle_failure(ctx, es, data, "stream read failed", 0, 0);
        return JS_UNDEFINED;
    }
    done = JS_ToBool(ctx, done_v);
    JS_FreeValue(ctx, done_v);
    if (done) {
        es_handle_failure(ctx, es, data, "stream closed", 0, 0);
        return JS_UNDEFINED;
    }
    val_v = JS_GetPropertyStr(ctx, arg, "value");
    if (JS_IsException(val_v)) {
        dyn_exc_drop(ctx);
        es_handle_failure(ctx, es, data, "stream read failed", 0, 0);
        return JS_UNDEFINED;
    }
    if (!JS_IsUndefined(val_v) && !JS_IsNull(val_v)) {
        const uint8_t* ptr = NULL;
        size_t len = 0;
        const char* owned = NULL;
        if (dyn_arg_bytes(ctx, val_v, DYN_ARG_BYTESINPUT, "EventSource", "chunk",
                &ptr, &len, &owned)
            < 0) {
            dyn_exc_drop(ctx);
            JS_FreeValue(ctx, val_v);
            es_handle_failure(ctx, es, data, "invalid stream chunk", 0, 1);
            return JS_UNDEFINED;
        }
        es->batch_len = 0;
        es->batch_oom = 0;
        {
            int rc = httpk_sse_feed(&es->sse, (const char*)ptr, len);
            size_t lid_n = 0;
            const char* lid = httpk_sse_last_id(&es->sse, &lid_n);
            if (owned)
                JS_FreeCString(ctx, owned);
            JS_FreeValue(ctx, val_v);
            if (es->sse.retry_ms >= 0) {
                int64_t rms = es->sse.retry_ms;
                if (rms > DYN_ES_MAX_RETRY_MS)
                    rms = DYN_ES_MAX_RETRY_MS;
                es->retry_ms = rms;
                es->sse.retry_ms = -1;
            }
            es_sync_last_id(es, lid, lid_n);
            if (rc == HTTPK_SSE_E_TOO_BIG || rc == HTTPK_SSE_E_OOM || es->batch_oom) {
                size_t k;
                for (k = 0; k < es->batch_len; k++)
                    JS_FreeValue(ctx, es->batch[k]);
                es->batch_len = 0;
                es_handle_failure(ctx, es, data,
                    rc == HTTPK_SSE_E_TOO_BIG ? "event exceeds maxEventBytes" : "out of memory",
                    0, 1);
                return JS_UNDEFINED;
            }
        }
        {
            size_t n = es->batch_len, k;
            JSValue* items = NULL;
            if (n > 0) {
                items = (JSValue*)malloc(n * sizeof *items);
                if (items) {
                    memcpy(items, es->batch, n * sizeof *items);
                } else {
                    for (k = 0; k < n; k++)
                        JS_FreeValue(ctx, es->batch[k]);
                    n = 0;
                }
                es->batch_len = 0;
            }
            for (k = 0; k < n; k++) {
                if (es->ready_state != DYN_ES_CLOSED) {
                    JSValue ev = items[k];
                    JSValue tv = JS_GetPropertyStr(ctx, ev, "event");
                    const char* tname = NULL;
                    if (JS_IsException(tv))
                        dyn_exc_drop(ctx);
                    else if (JS_IsString(tv))
                        tname = JS_ToCString(ctx, tv);
                    es_iter_push(ctx, es, ev);
                    es_dispatch(ctx, es, data, tname ? tname : "message", ev);
                    if (tname)
                        JS_FreeCString(ctx, tname);
                    JS_FreeValue(ctx, tv);
                }
                JS_FreeValue(ctx, items[k]);
            }
            free(items);
        }
    } else {
        JS_FreeValue(ctx, val_v);
    }
    if (es->ready_state != DYN_ES_CLOSED && (uint32_t)magic == es->gen)
        es_pump_read(ctx, es, data);
    return JS_UNDEFINED;
}

static void es_pump_read(JSContext* ctx, dyn_es_t* es, JSValueConst self)
{
    JSValue rfn, pr, rx;
    if (es->ready_state == DYN_ES_CLOSED || JS_IsUndefined(es->reader))
        return;
    rfn = JS_GetPropertyStr(ctx, es->reader, "read");
    if (JS_IsException(rfn)) {
        dyn_exc_drop(ctx);
        es_handle_failure(ctx, es, self, "stream reader missing read()", 0, 1);
        return;
    }
    if (!JS_IsFunction(ctx, rfn)) {
        JS_FreeValue(ctx, rfn);
        es_handle_failure(ctx, es, self, "stream reader missing read()", 0, 1);
        return;
    }
    pr = JS_Call(ctx, rfn, es->reader, 0, NULL);
    JS_FreeValue(ctx, rfn);
    if (JS_IsException(pr)) {
        dyn_exc_drop(ctx);
        es_handle_failure(ctx, es, self, "stream read failed", 0, 0);
        return;
    }
    rx = JS_NewPromiseReaction(ctx, es_on_read, self, (int)es->gen);
    if (JS_IsException(rx) || JS_PromiseReact(ctx, pr, rx) < 0) {
        dyn_exc_drop(ctx);
        JS_FreeValue(ctx, rx);
        JS_FreeValue(ctx, pr);
        es_handle_failure(ctx, es, self, "stream reaction failed", 0, 1);
        return;
    }
    JS_FreeValue(ctx, rx);
    JS_FreeValue(ctx, pr);
}

static JSValue es_on_fetch(JSContext* ctx, JSValueConst data, int magic,
    int is_reject, JSValueConst arg)
{
    dyn_es_t* es = (dyn_es_t*)JS_GetOpaque(data, dyn_es_class_id);
    JSValue st_v, ct_v, body, gr_fn, rd, open_ev;
    int32_t status = 0;
    const char* ct_s = NULL;
    int ct_ok = 0;

    if (!es || es->ready_state == DYN_ES_CLOSED || (uint32_t)magic != es->gen) {
        if (!is_reject)
            es_close_sresp(ctx, arg);
        return JS_UNDEFINED;
    }
    if (is_reject) {
        const char* why = NULL;
        JSValue mv = JS_IsObject(arg) ? JS_GetPropertyStr(ctx, arg, "message") : JS_UNDEFINED;
        if (JS_IsException(mv))
            dyn_exc_drop(ctx);
        else if (JS_IsString(mv))
            why = JS_ToCString(ctx, mv);
        es_handle_failure(ctx, es, data, why ? why : "fetch failed", 0, 0);
        if (why)
            JS_FreeCString(ctx, why);
        JS_FreeValue(ctx, mv);
        return JS_UNDEFINED;
    }
    st_v = JS_GetPropertyStr(ctx, arg, "status");
    if (JS_IsException(st_v) || JS_ToInt32(ctx, &status, st_v) < 0) {
        dyn_exc_drop(ctx);
        JS_FreeValue(ctx, st_v);
        es_close_sresp(ctx, arg);
        es_handle_failure(ctx, es, data, "invalid response", 0, 1);
        return JS_UNDEFINED;
    }
    JS_FreeValue(ctx, st_v);
    if (status != 200) {
        char msg[64];
        snprintf(msg, sizeof msg, "unexpected HTTP status %d", (int)status);
        es_close_sresp(ctx, arg);
        es_handle_failure(ctx, es, data, msg, (int)status, 1);
        return JS_UNDEFINED;
    }
    ct_v = JS_GetPropertyStr(ctx, arg, "contentType");
    if (JS_IsException(ct_v)) {
        dyn_exc_drop(ctx);
    } else if (JS_IsString(ct_v)) {
        ct_s = JS_ToCString(ctx, ct_v);
        ct_ok = es_ct_is_event_stream(ct_s);
        if (ct_s)
            JS_FreeCString(ctx, ct_s);
    } else if (JS_IsException(ct_v)) {
        dyn_exc_drop(ctx);
    }
    JS_FreeValue(ctx, ct_v);
    if (!ct_ok) {
        es_close_sresp(ctx, arg);
        es_handle_failure(ctx, es, data, "invalid Content-Type (expected text/event-stream)", 200, 1);
        return JS_UNDEFINED;
    }
    body = JS_GetPropertyStr(ctx, arg, "body");
    if (JS_IsException(body)) {
        dyn_exc_drop(ctx);
        es_close_sresp(ctx, arg);
        es_handle_failure(ctx, es, data, "response has no readable body", 200, 1);
        return JS_UNDEFINED;
    }
    if (!JS_IsObject(body)) {
        JS_FreeValue(ctx, body);
        es_close_sresp(ctx, arg);
        es_handle_failure(ctx, es, data, "response has no readable body", 200, 1);
        return JS_UNDEFINED;
    }
    gr_fn = JS_GetPropertyStr(ctx, body, "getReader");
    if (JS_IsException(gr_fn)) {
        dyn_exc_drop(ctx);
        JS_FreeValue(ctx, body);
        es_close_sresp(ctx, arg);
        es_handle_failure(ctx, es, data, "response body is not readable", 200, 1);
        return JS_UNDEFINED;
    }
    if (!JS_IsFunction(ctx, gr_fn)) {
        JS_FreeValue(ctx, gr_fn);
        JS_FreeValue(ctx, body);
        es_close_sresp(ctx, arg);
        es_handle_failure(ctx, es, data, "response body is not readable", 200, 1);
        return JS_UNDEFINED;
    }
    rd = JS_Call(ctx, gr_fn, body, 0, NULL);
    JS_FreeValue(ctx, gr_fn);
    JS_FreeValue(ctx, body);
    if (JS_IsException(rd)) {
        dyn_exc_drop(ctx);
        es_close_sresp(ctx, arg);
        es_handle_failure(ctx, es, data, "failed to acquire stream reader", 200, 1);
        return JS_UNDEFINED;
    }
    JS_FreeValue(ctx, es->sresp);
    es->sresp = JS_DupValue(ctx, arg);
    JS_FreeValue(ctx, es->reader);
    es->reader = rd;
    es->ready_state = DYN_ES_OPEN;
    es->retries = 0;

    open_ev = JS_NewObject(ctx);
    if (!JS_IsException(open_ev)) {
        sse_set_prop(ctx, open_ev, "type", JS_NewString(ctx, "open"));
        sse_set_prop(ctx, open_ev, "target", JS_DupValue(ctx, data));
        es_dispatch(ctx, es, data, "open", open_ev);
        JS_FreeValue(ctx, open_ev);
    } else {
        dyn_exc_drop(ctx);
    }
    if (es->ready_state != DYN_ES_CLOSED && (uint32_t)magic == es->gen)
        es_pump_read(ctx, es, data);
    return JS_UNDEFINED;
}

static JSValue es_build_headers(JSContext* ctx, dyn_es_t* es)
{
    JSValue out = JS_NewObject(ctx);
    int has_accept = 0;
    if (JS_IsException(out))
        return JS_EXCEPTION;
    if (JS_IsObject(es->headers)) {
        JSPropertyEnum* tab = NULL;
        uint32_t len = 0, i;
        if (JS_GetOwnPropertyNames(ctx, &tab, &len, es->headers,
                JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)
            < 0) {
            JS_FreeValue(ctx, out);
            return JS_EXCEPTION;
        }
        for (i = 0; i < len; i++) {
            const char* k = dyn_nat_atom_key(ctx, tab[i].atom);
            JSValue v;
            int skip_lid;
            if (!k) {
                JS_FreePropertyEnum(ctx, tab, len);
                JS_FreeValue(ctx, out);
                return JS_EXCEPTION;
            }
            if (strcasecmp(k, "accept") == 0)
                has_accept = 1;
            skip_lid = (es->last_id_len > 0 && es->last_id && strcasecmp(k, "last-event-id") == 0);
            JS_FreeCString(ctx, k);
            if (skip_lid)
                continue;
            v = JS_GetProperty(ctx, es->headers, tab[i].atom);
            if (JS_IsException(v) || JS_SetProperty(ctx, out, tab[i].atom, v) < 0) {
                JS_FreePropertyEnum(ctx, tab, len);
                JS_FreeValue(ctx, out);
                return JS_EXCEPTION;
            }
        }
        JS_FreePropertyEnum(ctx, tab, len);
    }
    if (!has_accept) {
        if (sse_set_prop(ctx, out, "Accept", JS_NewString(ctx, "text/event-stream")) < 0) {
            JS_FreeValue(ctx, out);
            return JS_EXCEPTION;
        }
    }
    if (es->last_id_len > 0 && es->last_id) {
        if (sse_set_prop(ctx, out, "Last-Event-ID", JS_NewStringLen(ctx, es->last_id, es->last_id_len)) < 0) {
            JS_FreeValue(ctx, out);
            return JS_EXCEPTION;
        }
    }
    return out;
}

static void es_connect(JSContext* ctx, dyn_es_t* es, JSValueConst self)
{
    JSValue hdrs, url_v, pr, rx;

    if (es->ready_state == DYN_ES_CLOSED)
        return;
    es->ready_state = DYN_ES_CONNECTING;
    es->gen++;
    es_reset_parser(es);

    if (JS_IsUndefined(es->client)) {
        JSValue cl_obj = dyn_http_client_ctor(ctx, JS_UNDEFINED, 0, NULL);
        dyn_http_client_t* cl;
        if (JS_IsException(cl_obj)) {
            dyn_exc_drop(ctx);
            es_handle_failure(ctx, es, self, "failed to create HTTPClient", 0, 1);
            return;
        }
        cl = (dyn_http_client_t*)dyn_res_native(ctx, cl_obj, dyn_http_client_class_id);
        if (cl) {
            cl->timeout_ms = 0;
            cl->max_body = (size_t)1 << 30;
        }
        es->client = cl_obj;
    }

    hdrs = es_build_headers(ctx, es);
    if (JS_IsException(hdrs)) {
        dyn_exc_drop(ctx);
        es_handle_failure(ctx, es, self, "failed to build headers", 0, 1);
        return;
    }
    url_v = JS_NewString(ctx, es->url);
    if (JS_IsException(url_v)) {
        dyn_exc_drop(ctx);
        JS_FreeValue(ctx, hdrs);
        es_handle_failure(ctx, es, self, "out of memory", 0, 1);
        return;
    }
    pr = hc_submit_async_ex(ctx, es->client, es->method, url_v, es->body, hdrs, 2);
    JS_FreeValue(ctx, url_v);
    JS_FreeValue(ctx, hdrs);
    if (JS_IsException(pr)) {
        dyn_exc_drop(ctx);
        es_handle_failure(ctx, es, self, "request failed", 0, 1);
        return;
    }
    rx = JS_NewPromiseReaction(ctx, es_on_fetch, self, (int)es->gen);
    if (JS_IsException(rx) || JS_PromiseReact(ctx, pr, rx) < 0) {
        dyn_exc_drop(ctx);
        JS_FreeValue(ctx, rx);
        JS_FreeValue(ctx, pr);
        es_handle_failure(ctx, es, self, "request reaction failed", 0, 1);
        return;
    }
    JS_FreeValue(ctx, rx);
    JS_FreeValue(ctx, pr);
}

static JSValue es_user_abort_cb(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* func_data)
{
    dyn_es_t* es = (dyn_es_t*)JS_GetOpaque(func_data[0], dyn_es_class_id);
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    if (es)
        es_close_internal(ctx, es);
    return JS_UNDEFINED;
}

static void dyn_es_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_es_t* es = (dyn_es_t*)JS_GetOpaque(val, dyn_es_class_id);
    size_t i;
    if (!es)
        return;
    httpk_sse_free(&es->sse);
    free(es->url);
    free(es->method);
    free(es->last_id);
    JS_FreeValueRT(rt, es->self_pin);
    JS_FreeValueRT(rt, es->headers);
    JS_FreeValueRT(rt, es->body);
    JS_FreeValueRT(rt, es->onopen);
    JS_FreeValueRT(rt, es->onmessage);
    JS_FreeValueRT(rt, es->onerror);
    JS_FreeValueRT(rt, es->user_signal);
    JS_FreeValueRT(rt, es->user_abort_fn);
    JS_FreeValueRT(rt, es->client);
    JS_FreeValueRT(rt, es->sresp);
    JS_FreeValueRT(rt, es->reader);
    JS_FreeValueRT(rt, es->timer_id);
    for (i = 0; i < es->n_listeners; i++) {
        free(es->listeners[i].type);
        JS_FreeValueRT(rt, es->listeners[i].fn);
    }
    free(es->listeners);
    for (i = es->q_head; i < es->q_len; i++)
        JS_FreeValueRT(rt, es->q[i]);
    free(es->q);
    for (i = es->w_head; i < es->w_len; i++)
        JS_FreeValueRT(rt, es->waiters[i]);
    free(es->waiters);
    for (i = 0; i < es->batch_len; i++)
        JS_FreeValueRT(rt, es->batch[i]);
    free(es->batch);
    free(es);
}

static void dyn_es_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    dyn_es_t* es = (dyn_es_t*)JS_GetOpaque(val, dyn_es_class_id);
    size_t i;
    if (!es)
        return;
    JS_MarkValue(rt, es->headers, mark_func);
    JS_MarkValue(rt, es->body, mark_func);
    JS_MarkValue(rt, es->onopen, mark_func);
    JS_MarkValue(rt, es->onmessage, mark_func);
    JS_MarkValue(rt, es->onerror, mark_func);
    JS_MarkValue(rt, es->user_signal, mark_func);
    JS_MarkValue(rt, es->user_abort_fn, mark_func);
    JS_MarkValue(rt, es->client, mark_func);
    JS_MarkValue(rt, es->sresp, mark_func);
    JS_MarkValue(rt, es->reader, mark_func);
    JS_MarkValue(rt, es->timer_id, mark_func);
    for (i = 0; i < es->n_listeners; i++)
        JS_MarkValue(rt, es->listeners[i].fn, mark_func);
    for (i = es->q_head; i < es->q_len; i++)
        JS_MarkValue(rt, es->q[i], mark_func);
    for (i = es->w_head; i < es->w_len; i++)
        JS_MarkValue(rt, es->waiters[i], mark_func);
    for (i = 0; i < es->batch_len; i++)
        JS_MarkValue(rt, es->batch[i], mark_func);
}

static JSValue es_clone_headers_opt(JSContext* ctx, JSValueConst v)
{
    JSValue out;
    JSPropertyEnum* tab = NULL;
    uint32_t len = 0, i;
    if (!JS_IsObject(v) || JS_IsFunction(ctx, v) || JS_IsArray(ctx, v))
        return JS_ThrowTypeError(ctx, "EventSource: headers must be an object");
    out = JS_NewObject(ctx);
    if (JS_IsException(out))
        return JS_EXCEPTION;
    if (JS_GetOwnPropertyNames(ctx, &tab, &len, v,
            JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)
        < 0) {
        JS_FreeValue(ctx, out);
        return JS_EXCEPTION;
    }
    for (i = 0; i < len; i++) {
        JSValue kv = JS_AtomToString(ctx, tab[i].atom);
        const char *ks = NULL, *vs = NULL;
        size_t kn = 0, vn = 0;
        JSValue pv;
        if (JS_IsException(kv)) {
            JS_FreePropertyEnum(ctx, tab, len);
            JS_FreeValue(ctx, out);
            return JS_EXCEPTION;
        }
        ks = JS_ToCStringLen(ctx, &kn, kv);
        JS_FreeValue(ctx, kv);
        if (!ks) {
            JS_FreePropertyEnum(ctx, tab, len);
            JS_FreeValue(ctx, out);
            return JS_EXCEPTION;
        }
        if (kn == 0 || strlen(ks) != kn || !httpk_name_ok(ks, kn)) {
            JS_FreeCString(ctx, ks);
            JS_FreePropertyEnum(ctx, tab, len);
            JS_FreeValue(ctx, out);
            return JS_ThrowTypeError(ctx, "EventSource: invalid header name");
        }
        JS_FreeCString(ctx, ks);
        pv = JS_GetProperty(ctx, v, tab[i].atom);
        if (JS_IsException(pv)) {
            JS_FreePropertyEnum(ctx, tab, len);
            JS_FreeValue(ctx, out);
            return JS_EXCEPTION;
        }
        if (!JS_IsString(pv)) {
            JS_FreeValue(ctx, pv);
            JS_FreePropertyEnum(ctx, tab, len);
            JS_FreeValue(ctx, out);
            return JS_ThrowTypeError(ctx, "EventSource: header values must be strings");
        }
        vs = JS_ToCStringLen(ctx, &vn, pv);
        if (!vs) {
            JS_FreeValue(ctx, pv);
            JS_FreePropertyEnum(ctx, tab, len);
            JS_FreeValue(ctx, out);
            return JS_EXCEPTION;
        }
        if (memchr(vs, '\r', vn) || memchr(vs, '\n', vn) || memchr(vs, '\0', vn)) {
            JS_FreeCString(ctx, vs);
            JS_FreeValue(ctx, pv);
            JS_FreePropertyEnum(ctx, tab, len);
            JS_FreeValue(ctx, out);
            return JS_ThrowTypeError(ctx, "EventSource: header value cannot contain CR, LF, or NUL");
        }
        JS_FreeCString(ctx, vs);
        if (JS_SetProperty(ctx, out, tab[i].atom, pv) < 0) {
            JS_FreePropertyEnum(ctx, tab, len);
            JS_FreeValue(ctx, out);
            return JS_EXCEPTION;
        }
    }
    JS_FreePropertyEnum(ctx, tab, len);
    return out;
}

static JSValue dyn_es_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    static const char* const keys[] = {
        "headers", "method", "body", "retryMs", "maxRetries",
        "maxEventBytes", "signal", "lastEventId"
    };
    const char* url_s = NULL;
    size_t url_n = 0;
    dyn_url_t parsed_url;
    dyn_es_t* es = NULL;
    JSValue proto, obj = JS_UNDEFINED;
    int64_t retry_ms = DYN_ES_DEFAULT_RETRY_MS;
    int64_t max_retries = -1;
    int64_t max_ev = DYN_SSE_DEFAULT_MAX_EVENT;
    int pre_aborted = 0;
    JSValue sig_val = JS_UNDEFINED;
    JSValue hdr_clone = JS_UNDEFINED;
    JSValue body_val = JS_UNDEFINED;
    char* method_own = NULL;
    char* init_last_id = NULL;
    size_t init_last_id_n = 0;

    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "EventSource: must be called with new");
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "EventSource: url is required");
    if (dyn_arg_str(ctx, argv[0], "EventSource", "url", &url_s, &url_n) < 0)
        return JS_EXCEPTION;
    if (strlen(url_s) != url_n
        || (strncmp(url_s, "http://", 7) != 0 && strncmp(url_s, "https://", 8) != 0)
        || dyn_parse_url(url_s, &parsed_url) < 0) {
        JS_FreeCString(ctx, url_s);
        return JS_ThrowTypeError(ctx, "EventSource: url must be an http:// or https:// URL");
    }
    if (dyn_opts_bag(ctx, argc, argv, 1, keys, (int)countof(keys), "EventSource") < 0) {
        JS_FreeCString(ctx, url_s);
        return JS_EXCEPTION;
    }
    if (argc > 1 && JS_IsObject(argv[1])) {
        JSValue opts = argv[1], v;

        v = JS_GetPropertyStr(ctx, opts, "headers");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            hdr_clone = es_clone_headers_opt(ctx, v);
            JS_FreeValue(ctx, v);
            if (JS_IsException(hdr_clone))
                goto fail;
        } else {
            JS_FreeValue(ctx, v);
        }

        v = JS_GetPropertyStr(ctx, opts, "method");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            const char* ms = NULL;
            size_t mn = 0;
            if (dyn_arg_str(ctx, v, "EventSource", "method", &ms, &mn) < 0) {
                JS_FreeValue(ctx, v);
                goto fail;
            }
            if (!dyn_method_valid(ms, mn)) {
                JS_FreeCString(ctx, ms);
                JS_FreeValue(ctx, v);
                JS_ThrowTypeError(ctx, "EventSource: invalid HTTP method");
                goto fail;
            }
            method_own = (char*)malloc(mn + 1);
            if (!method_own) {
                JS_FreeCString(ctx, ms);
                JS_FreeValue(ctx, v);
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            memcpy(method_own, ms, mn);
            method_own[mn] = '\0';
            JS_FreeCString(ctx, ms);
        }
        JS_FreeValue(ctx, v);

        v = JS_GetPropertyStr(ctx, opts, "body");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            const uint8_t* bp = NULL;
            size_t bn = 0;
            const char* bown = NULL;
            if (dyn_arg_bytes(ctx, v, DYN_ARG_BYTESINPUT, "EventSource", "body", &bp, &bn, &bown) < 0) {
                JS_FreeValue(ctx, v);
                goto fail;
            }
            if (JS_IsString(v)) {
                body_val = JS_DupValue(ctx, v);
            } else {
                body_val = dyn_nat_u8_copy(ctx, bp, bn);
            }
            if (bown)
                JS_FreeCString(ctx, bown);
            JS_FreeValue(ctx, v);
            if (JS_IsException(body_val))
                goto fail;
        } else {
            JS_FreeValue(ctx, v);
        }

        v = JS_GetPropertyStr(ctx, opts, "retryMs");
        if (JS_IsException(v))
            goto fail;
        if (dyn_arg_int_opt(ctx, v, "EventSource", "retryMs", 0, DYN_ES_MAX_RETRY_MS, &retry_ms) < 0) {
            JS_FreeValue(ctx, v);
            goto fail;
        }
        JS_FreeValue(ctx, v);

        v = JS_GetPropertyStr(ctx, opts, "maxRetries");
        if (JS_IsException(v))
            goto fail;
        if (dyn_arg_int_opt(ctx, v, "EventSource", "maxRetries", 0, 1000000, &max_retries) < 0) {
            JS_FreeValue(ctx, v);
            goto fail;
        }
        JS_FreeValue(ctx, v);

        v = JS_GetPropertyStr(ctx, opts, "maxEventBytes");
        if (JS_IsException(v))
            goto fail;
        if (dyn_arg_int_opt(ctx, v, "EventSource", "maxEventBytes",
                DYN_SSE_MIN_EVENT, DYN_SSE_MAX_EVENT, &max_ev)
            < 0) {
            JS_FreeValue(ctx, v);
            goto fail;
        }
        JS_FreeValue(ctx, v);

        v = JS_GetPropertyStr(ctx, opts, "lastEventId");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            const char* ls = NULL;
            size_t ln = 0;
            if (dyn_arg_str(ctx, v, "EventSource", "lastEventId", &ls, &ln) < 0) {
                JS_FreeValue(ctx, v);
                goto fail;
            }
            if (memchr(ls, '\r', ln) || memchr(ls, '\n', ln) || memchr(ls, '\0', ln)) {
                JS_FreeCString(ctx, ls);
                JS_FreeValue(ctx, v);
                JS_ThrowTypeError(ctx, "EventSource: lastEventId cannot contain CR, LF, or NUL");
                goto fail;
            }
            if (ln > 0) {
                init_last_id = (char*)malloc(ln + 1);
                if (!init_last_id) {
                    JS_FreeCString(ctx, ls);
                    JS_FreeValue(ctx, v);
                    JS_ThrowOutOfMemory(ctx);
                    goto fail;
                }
                memcpy(init_last_id, ls, ln);
                init_last_id[ln] = '\0';
                init_last_id_n = ln;
            }
            JS_FreeCString(ctx, ls);
        }
        JS_FreeValue(ctx, v);

        v = JS_GetPropertyStr(ctx, opts, "signal");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            JSValue ab, add_fn, rm_fn;
            if (!JS_IsObject(v)) {
                JS_FreeValue(ctx, v);
                JS_ThrowTypeError(ctx, "EventSource: signal must be an AbortSignal");
                goto fail;
            }
            ab = JS_GetPropertyStr(ctx, v, "aborted");
            add_fn = JS_GetPropertyStr(ctx, v, "addEventListener");
            rm_fn = JS_GetPropertyStr(ctx, v, "removeEventListener");
            if (JS_IsException(ab) || JS_IsException(add_fn) || JS_IsException(rm_fn)) {
                JS_FreeValue(ctx, ab);
                JS_FreeValue(ctx, add_fn);
                JS_FreeValue(ctx, rm_fn);
                JS_FreeValue(ctx, v);
                goto fail;
            }
            if (!JS_IsBool(ab) || !JS_IsFunction(ctx, add_fn) || !JS_IsFunction(ctx, rm_fn)) {
                JS_FreeValue(ctx, ab);
                JS_FreeValue(ctx, add_fn);
                JS_FreeValue(ctx, rm_fn);
                JS_FreeValue(ctx, v);
                JS_ThrowTypeError(ctx, "EventSource: signal must be an AbortSignal");
                goto fail;
            }
            pre_aborted = JS_ToBool(ctx, ab);
            JS_FreeValue(ctx, ab);
            JS_FreeValue(ctx, add_fn);
            JS_FreeValue(ctx, rm_fn);
            sig_val = v;
        } else {
            JS_FreeValue(ctx, v);
        }
    }

    if (!method_own) {
        method_own = strdup("GET");
        if (!method_own) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
    }
    if (max_retries < 0)
        max_retries = strcasecmp(method_own, "GET") == 0 ? DYN_ES_DEFAULT_MAX_RETRIES_GET : 0;

    es = (dyn_es_t*)calloc(1, sizeof *es);
    if (!es) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    es->ctx = ctx;
    es->url = strdup(url_s);
    if (!es->url) {
        free(es);
        es = NULL;
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    es->method = method_own;
    method_own = NULL;
    es->last_id = init_last_id;
    es->last_id_len = init_last_id_n;
    init_last_id = NULL;
    es->max_event = (size_t)max_ev;
    es->retry_ms = retry_ms;
    es->max_retries = max_retries;
    es->ready_state = pre_aborted ? DYN_ES_CLOSED : DYN_ES_CONNECTING;
    es->self_pin = JS_UNDEFINED;
    es->headers = hdr_clone;
    hdr_clone = JS_UNDEFINED;
    es->body = body_val;
    body_val = JS_UNDEFINED;
    es->onopen = JS_NULL;
    es->onmessage = JS_NULL;
    es->onerror = JS_NULL;
    es->user_signal = JS_UNDEFINED;
    es->user_abort_fn = JS_UNDEFINED;
    es->client = JS_UNDEFINED;
    es->sresp = JS_UNDEFINED;
    es->reader = JS_UNDEFINED;
    es->timer_id = JS_UNDEFINED;
    httpk_sse_init(&es->sse, es_on_sse_event, es, es->max_event);
    if (es->last_id_len > 0 && es->last_id)
        dyn_sb_put(&es->sse.id, es->last_id, es->last_id_len);

    JS_FreeCString(ctx, url_s);
    url_s = NULL;

    proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto))
        goto fail_es;
    if (!JS_IsObject(proto)) {
        JS_FreeValue(ctx, proto);
        proto = JS_GetClassProto(ctx, dyn_es_class_id);
    }
    obj = JS_NewObjectProtoClass(ctx, proto, dyn_es_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj))
        goto fail_es;
    JS_SetOpaque(obj, es);

    if (!pre_aborted) {
        es->self_pin = JS_DupValue(ctx, obj);
        if (!JS_IsUndefined(sig_val)) {
            JSValue afn = JS_NewCFunctionData(ctx, es_user_abort_cb, 0, 0, 1, &obj);
            if (!JS_IsException(afn)) {
                JSValue add_fn = JS_GetPropertyStr(ctx, sig_val, "addEventListener");
                if (JS_IsException(add_fn)) {
                    dyn_exc_drop(ctx);
                } else if (JS_IsFunction(ctx, add_fn)) {
                    JSValue sig_local = JS_DupValue(ctx, sig_val);
                    JSValue args[2] = { JS_NewString(ctx, "abort"), JS_DupValue(ctx, afn) };
                    JSValue rv;
                    es->user_signal = sig_val;
                    es->user_abort_fn = afn;
                    sig_val = JS_UNDEFINED;
                    rv = JS_Call(ctx, add_fn, sig_local, 2, (JSValueConst*)args);
                    if (JS_IsException(rv))
                        dyn_exc_drop(ctx);
                    JS_FreeValue(ctx, rv);
                    JS_FreeValue(ctx, args[0]);
                    JS_FreeValue(ctx, args[1]);
                    JS_FreeValue(ctx, sig_local);
                    if (es->ready_state == DYN_ES_CLOSED)
                        es_detach_user_signal(ctx, es);
                } else {
                    if (JS_IsException(add_fn))
                        dyn_exc_drop(ctx);
                    JS_FreeValue(ctx, afn);
                }
                JS_FreeValue(ctx, add_fn);
            } else {
                dyn_exc_drop(ctx);
            }
        }
        JS_FreeValue(ctx, sig_val);
        if (es->ready_state != DYN_ES_CLOSED)
            es_connect(ctx, es, obj);
    } else {
        JS_FreeValue(ctx, sig_val);
    }
    return obj;

fail_es:
    httpk_sse_free(&es->sse);
    free(es->url);
    free(es->method);
    free(es->last_id);
    JS_FreeValue(ctx, es->headers);
    JS_FreeValue(ctx, es->body);
    free(es);
    JS_FreeValue(ctx, sig_val);
    return JS_EXCEPTION;

fail:
    if (url_s)
        JS_FreeCString(ctx, url_s);
    free(method_own);
    free(init_last_id);
    JS_FreeValue(ctx, hdr_clone);
    JS_FreeValue(ctx, body_val);
    JS_FreeValue(ctx, sig_val);
    return JS_EXCEPTION;
}

static dyn_es_t* es_this(JSContext* ctx, JSValueConst this_val)
{
    dyn_es_t* es = (dyn_es_t*)JS_GetOpaque2(ctx, this_val, dyn_es_class_id);
    return es;
}

static JSValue dyn_es_get_url(JSContext* ctx, JSValueConst this_val)
{
    dyn_es_t* es = es_this(ctx, this_val);
    if (!es)
        return JS_EXCEPTION;
    return JS_NewString(ctx, es->url);
}

static JSValue dyn_es_get_ready_state(JSContext* ctx, JSValueConst this_val)
{
    dyn_es_t* es = es_this(ctx, this_val);
    if (!es)
        return JS_EXCEPTION;
    return JS_NewInt32(ctx, es->ready_state);
}

static JSValue dyn_es_get_last_id(JSContext* ctx, JSValueConst this_val)
{
    dyn_es_t* es = es_this(ctx, this_val);
    if (!es)
        return JS_EXCEPTION;
    return JS_NewStringLen(ctx, es->last_id ? es->last_id : "", es->last_id_len);
}

static JSValue dyn_es_get_closed(JSContext* ctx, JSValueConst this_val)
{
    dyn_es_t* es = es_this(ctx, this_val);
    if (!es)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, es->ready_state == DYN_ES_CLOSED);
}

static JSValue dyn_es_get_handler(JSContext* ctx, JSValueConst this_val, int magic)
{
    dyn_es_t* es = es_this(ctx, this_val);
    if (!es)
        return JS_EXCEPTION;
    if (magic == 0)
        return JS_DupValue(ctx, es->onopen);
    if (magic == 1)
        return JS_DupValue(ctx, es->onmessage);
    return JS_DupValue(ctx, es->onerror);
}

static JSValue dyn_es_set_handler(JSContext* ctx, JSValueConst this_val,
    JSValueConst val, int magic)
{
    dyn_es_t* es = es_this(ctx, this_val);
    JSValue* slot;
    if (!es)
        return JS_EXCEPTION;
    slot = magic == 0 ? &es->onopen : magic == 1 ? &es->onmessage : &es->onerror;
    JS_FreeValue(ctx, *slot);
    *slot = JS_IsFunction(ctx, val) ? JS_DupValue(ctx, val) : JS_NULL;
    return JS_UNDEFINED;
}

static JSValue dyn_es_add_listener(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_es_t* es = es_this(ctx, this_val);
    const char* t = NULL;
    size_t tn = 0, i;
    char* copy;
    if (!es)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "EventSource.addEventListener: type and listener are required");
    if (dyn_arg_str(ctx, argv[0], "EventSource.addEventListener", "type", &t, &tn) < 0)
        return JS_EXCEPTION;
    if (!JS_IsFunction(ctx, argv[1])) {
        JS_FreeCString(ctx, t);
        return JS_ThrowTypeError(ctx, "EventSource.addEventListener: listener must be a function");
    }
    for (i = 0; i < es->n_listeners; i++) {
        if (strcmp(es->listeners[i].type, t) == 0
            && JS_VALUE_GET_PTR(es->listeners[i].fn) == JS_VALUE_GET_PTR(argv[1])) {
            JS_FreeCString(ctx, t);
            return JS_UNDEFINED;
        }
    }
    if (es->n_listeners == es->cap_listeners) {
        size_t nc = es->cap_listeners ? es->cap_listeners * 2 : 8;
        dyn_es_listener_t* nl = (dyn_es_listener_t*)realloc(es->listeners, nc * sizeof *nl);
        if (!nl) {
            JS_FreeCString(ctx, t);
            return JS_ThrowOutOfMemory(ctx);
        }
        es->listeners = nl;
        es->cap_listeners = nc;
    }
    copy = strdup(t);
    JS_FreeCString(ctx, t);
    if (!copy)
        return JS_ThrowOutOfMemory(ctx);
    es->listeners[es->n_listeners].type = copy;
    es->listeners[es->n_listeners].fn = JS_DupValue(ctx, argv[1]);
    es->n_listeners++;
    return JS_UNDEFINED;
}

static JSValue dyn_es_remove_listener(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_es_t* es = es_this(ctx, this_val);
    const char* t = NULL;
    size_t tn = 0, i;
    if (!es)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "EventSource.removeEventListener: type and listener are required");
    if (dyn_arg_str(ctx, argv[0], "EventSource.removeEventListener", "type", &t, &tn) < 0)
        return JS_EXCEPTION;
    if (!JS_IsFunction(ctx, argv[1])) {
        JS_FreeCString(ctx, t);
        return JS_ThrowTypeError(ctx, "EventSource.removeEventListener: listener must be a function");
    }
    for (i = 0; i < es->n_listeners; i++) {
        if (strcmp(es->listeners[i].type, t) == 0
            && JS_VALUE_GET_PTR(es->listeners[i].fn) == JS_VALUE_GET_PTR(argv[1])) {
            free(es->listeners[i].type);
            JS_FreeValue(ctx, es->listeners[i].fn);
            if (i + 1 < es->n_listeners)
                memmove(&es->listeners[i], &es->listeners[i + 1],
                    (es->n_listeners - i - 1) * sizeof *es->listeners);
            es->n_listeners--;
            break;
        }
    }
    JS_FreeCString(ctx, t);
    return JS_UNDEFINED;
}

static JSValue dyn_es_close_method(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_es_t* es = es_this(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!es)
        return JS_EXCEPTION;
    es_close_internal(ctx, es);
    return JS_UNDEFINED;
}

static JSValue dyn_es_async_dispose(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_es_t* es = es_this(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!es)
        return JS_EXCEPTION;
    es_close_internal(ctx, es);
    return JS_PromiseResolveValue(ctx, JS_UNDEFINED);
}

static void dyn_es_iter_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_es_iter_t* it = (dyn_es_iter_t*)JS_GetOpaque(val, dyn_es_iter_class_id);
    if (!it)
        return;
    JS_FreeValueRT(rt, it->es_obj);
    free(it);
}

static void dyn_es_iter_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    dyn_es_iter_t* it = (dyn_es_iter_t*)JS_GetOpaque(val, dyn_es_iter_class_id);
    if (!it)
        return;
    JS_MarkValue(rt, it->es_obj, mark_func);
}

static JSValue dyn_es_iter_next(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_es_iter_t* it = (dyn_es_iter_t*)JS_GetOpaque2(ctx, this_val, dyn_es_iter_class_id);
    dyn_es_t* es;
    (void)argc;
    (void)argv;
    if (!it)
        return JS_EXCEPTION;
    es = (dyn_es_t*)JS_GetOpaque(it->es_obj, dyn_es_class_id);
    if (!es)
        return JS_ThrowTypeError(ctx, "invalid EventSource iterator");
    if (es->q_head < es->q_len) {
        JSValue ev = es->q[es->q_head++];
        JSValue res, pr;
        if (es->q_head == es->q_len)
            es->q_head = es->q_len = 0;
        res = JS_NewIterResult(ctx, ev, 0);
        if (JS_IsException(res))
            return JS_EXCEPTION;
        pr = JS_PromiseResolveValue(ctx, res);
        JS_FreeValue(ctx, res);
        return pr;
    }
    if (es->ready_state == DYN_ES_CLOSED) {
        JSValue res = JS_NewIterResult(ctx, JS_UNDEFINED, 1);
        JSValue pr;
        if (JS_IsException(res))
            return JS_EXCEPTION;
        pr = JS_PromiseResolveValue(ctx, res);
        JS_FreeValue(ctx, res);
        return pr;
    }
    {
        JSValue pr = JS_NewPromisePending(ctx);
        if (JS_IsException(pr))
            return JS_EXCEPTION;
        if (es->w_len == es->w_cap) {
            if (es->w_head > 0) {
                size_t rem = es->w_len - es->w_head;
                if (rem > 0)
                    memmove(es->waiters, es->waiters + es->w_head, rem * sizeof *es->waiters);
                es->w_len = rem;
                es->w_head = 0;
            }
            if (es->w_len == es->w_cap) {
                size_t nc = es->w_cap ? es->w_cap * 2 : 8;
                JSValue* nw = (JSValue*)realloc(es->waiters, nc * sizeof *nw);
                if (!nw) {
                    JS_FreeValue(ctx, pr);
                    return JS_ThrowOutOfMemory(ctx);
                }
                es->waiters = nw;
                es->w_cap = nc;
            }
        }
        es->waiters[es->w_len++] = JS_DupValue(ctx, pr);
        return pr;
    }
}

static JSValue dyn_es_iter_return(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_es_iter_t* it = (dyn_es_iter_t*)JS_GetOpaque2(ctx, this_val, dyn_es_iter_class_id);
    dyn_es_t* es;
    JSValue res, pr;
    (void)argc;
    (void)argv;
    if (!it)
        return JS_EXCEPTION;
    es = (dyn_es_t*)JS_GetOpaque(it->es_obj, dyn_es_class_id);
    if (es)
        es_close_internal(ctx, es);
    res = JS_NewIterResult(ctx, JS_UNDEFINED, 1);
    if (JS_IsException(res))
        return JS_EXCEPTION;
    pr = JS_PromiseResolveValue(ctx, res);
    JS_FreeValue(ctx, res);
    return pr;
}

static JSValue dyn_es_iter_self(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return JS_DupValue(ctx, this_val);
}

static JSValue dyn_es_async_iter(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_es_t* es = es_this(ctx, this_val);
    dyn_es_iter_t* it;
    JSValue obj;
    (void)argc;
    (void)argv;
    if (!es)
        return JS_EXCEPTION;
    es->iter_active = 1;
    it = (dyn_es_iter_t*)calloc(1, sizeof *it);
    if (!it)
        return JS_ThrowOutOfMemory(ctx);
    obj = JS_NewObjectClass(ctx, (int)dyn_es_iter_class_id);
    if (JS_IsException(obj)) {
        free(it);
        return JS_EXCEPTION;
    }
    it->es_obj = JS_DupValue(ctx, this_val);
    JS_SetOpaque(obj, it);
    return obj;
}

static const JSCFunctionListEntry dyn_es_iter_proto[] = {
    JS_CFUNC_DEF("next", 0, dyn_es_iter_next),
    JS_CFUNC_DEF("return", 0, dyn_es_iter_return),
    JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, dyn_es_iter_self),
};

static const JSClassDef dyn_es_iter_class = {
    "EventSourceIterator",
    .finalizer = dyn_es_iter_finalizer,
    .gc_mark = dyn_es_iter_gc_mark,
};

static const JSCFunctionListEntry dyn_es_proto[] = {
    JS_CGETSET_DEF("url", dyn_es_get_url, NULL),
    JS_CGETSET_DEF("readyState", dyn_es_get_ready_state, NULL),
    JS_CGETSET_DEF("lastEventId", dyn_es_get_last_id, NULL),
    JS_CGETSET_DEF("closed", dyn_es_get_closed, NULL),
    JS_CGETSET_MAGIC_DEF("onopen", dyn_es_get_handler, dyn_es_set_handler, 0),
    JS_CGETSET_MAGIC_DEF("onmessage", dyn_es_get_handler, dyn_es_set_handler, 1),
    JS_CGETSET_MAGIC_DEF("onerror", dyn_es_get_handler, dyn_es_set_handler, 2),
    JS_CFUNC_DEF("addEventListener", 2, dyn_es_add_listener),
    JS_CFUNC_DEF("removeEventListener", 2, dyn_es_remove_listener),
    JS_CFUNC_DEF("close", 0, dyn_es_close_method),
    JS_CFUNC_DEF("dispose", 0, dyn_es_close_method),
    JS_CFUNC_DEF("[Symbol.dispose]", 0, dyn_es_close_method),
    JS_CFUNC_DEF("[Symbol.asyncDispose]", 0, dyn_es_async_dispose),
    JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, dyn_es_async_iter),
    JS_PROP_INT32_DEF("CONNECTING", DYN_ES_CONNECTING, JS_PROP_ENUMERABLE),
    JS_PROP_INT32_DEF("OPEN", DYN_ES_OPEN, JS_PROP_ENUMERABLE),
    JS_PROP_INT32_DEF("CLOSED", DYN_ES_CLOSED, JS_PROP_ENUMERABLE),
};

static const JSClassDef dyn_es_class = {
    "EventSource",
    .finalizer = dyn_es_finalizer,
    .gc_mark = dyn_es_gc_mark,
};

int dyn_sse_client_register(JSContext* ctx, JSModuleDef* m,
    int (*reg)(JSContext*, JSModuleDef*, JSClassID*, const JSClassDef*,
        const JSCFunctionListEntry*, int, JSCFunction*, const char*))
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue proto, ctor, ip;

    if (reg(ctx, m, &dyn_sse_parser_class_id, &dyn_sse_parser_class,
            dyn_sse_parser_proto, (int)countof(dyn_sse_parser_proto),
            (JSCFunction*)dyn_sse_parser_ctor, "SSEParser")
        < 0)
        return -1;

    if (!JS_NewClassID(&dyn_es_iter_class_id)) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (!JS_IsRegisteredClass(rt, dyn_es_iter_class_id)) {
        if (JS_NewClass(rt, dyn_es_iter_class_id, &dyn_es_iter_class) < 0) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        ip = JS_NewObject(ctx);
        if (JS_IsException(ip))
            return -1;
        if (JS_SetPropertyFunctionList(ctx, ip, dyn_es_iter_proto, (int)countof(dyn_es_iter_proto)) < 0) {
            JS_FreeValue(ctx, ip);
            return -1;
        }
        JS_SetClassProto(ctx, dyn_es_iter_class_id, ip);
    }

    if (!JS_NewClassID(&dyn_es_class_id)) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (JS_IsRegisteredClass(rt, dyn_es_class_id)) {
        proto = JS_GetClassProto(ctx, dyn_es_class_id);
        ctor = JS_GetPropertyStr(ctx, proto, "constructor");
        JS_FreeValue(ctx, proto);
        if (JS_IsException(ctor))
            return -1;
        if (!JS_IsFunction(ctx, ctor)) {
            JS_FreeValue(ctx, ctor);
            return -1;
        }
        return JS_SetModuleExport(ctx, m, "EventSource", ctor);
    }
    if (JS_NewClass(rt, dyn_es_class_id, &dyn_es_class) < 0) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, dyn_es_proto, (int)countof(dyn_es_proto)) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, dyn_es_class_id, proto);
    ctor = JS_NewCFunction2(ctx, (JSCFunction*)dyn_es_ctor, "EventSource", 1, JS_CFUNC_constructor, 0);
    if (JS_IsException(ctor))
        return -1;
    JS_SetConstructor(ctx, ctor, proto);
    JS_DefinePropertyValueStr(ctx, ctor, "CONNECTING", JS_NewInt32(ctx, DYN_ES_CONNECTING), JS_PROP_ENUMERABLE);
    JS_DefinePropertyValueStr(ctx, ctor, "OPEN", JS_NewInt32(ctx, DYN_ES_OPEN), JS_PROP_ENUMERABLE);
    JS_DefinePropertyValueStr(ctx, ctor, "CLOSED", JS_NewInt32(ctx, DYN_ES_CLOSED), JS_PROP_ENUMERABLE);
    return JS_SetModuleExport(ctx, m, "EventSource", ctor);
}

#endif

#include "jobqueue-internal.h"
#include "core/dyn-harden.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_JOBQUEUE) && defined(CONFIG_SQLITE)

typedef struct jqm_rt {
    struct jqm_rt* next;
    JSRuntime* rt;
} jqm_rt_t;

static JSClassID jqm_class_id;
static _Thread_local jqm_q_t* jqm_all;
static _Thread_local jqm_rt_t* jqm_rts;

void jqm_req_free(JSRuntime* rt, jqm_req_t* r)
{
    JS_FreeValueRT(rt, r->resolve);
    JS_FreeValueRT(rt, r->reject);
    JS_FreeValueRT(rt, r->worker);
    jq_op_clear(&r->op);
    free(r->data);
    free(r->key);
    free(r->name);
    free(r->expr);
    free(r->tz);
    free(r);
}

static void jqm_drop_list(JSRuntime* rt, jqm_req_t* r)
{
    while (r) {
        jqm_req_t* next = r->next;
        jqm_req_free(rt, r);
        r = next;
    }
}

static void jqm_destroy(jqm_q_t* q)
{
    if (q->prev)
        q->prev->next = q->next;
    else
        jqm_all = q->next;
    if (q->next)
        q->next->prev = q->prev;
    jqm_drop_list(q->rt, q->batch);
    jqm_drop_list(q->rt, q->head);
    jqm_drop_list(q->rt, q->closers);
    jq_free(q->store);
    free(q);
}

void jqm_idle_destroy(jqm_q_t* q)
{
    if (q->orphan && !q->workers && !q->pumping && !q->batch && !q->head && !q->held)
        jqm_destroy(q);
}

/* the reactor is gone and its workers have finished, so no batch is running any more */
static void jqm_reap(void)
{
    jqm_q_t *q = jqm_all, *next;
    for (; q; q = next) {
        next = q->next;
        if (!q->dead)
            continue;
        jqm_drop_list(q->rt, q->batch);
        jqm_drop_list(q->rt, q->head);
        jqm_drop_list(q->rt, q->closers);
        q->batch = q->head = q->tail = q->closers = NULL;
        if (q->orphan && !q->workers)
            jqm_destroy(q);
    }
}

static void jqm_req_forget(JSRuntime* rt, jqm_req_t* r)
{
    for (; r; r = r->next) {
        JS_FreeValueRT(rt, r->resolve);
        JS_FreeValueRT(rt, r->reject);
        JS_FreeValueRT(rt, r->worker);
        r->resolve = r->reject = r->worker = JS_UNDEFINED;
    }
}

static void jqm_rt_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    jqm_rt_t *h = opaque, **pp;
    jqm_q_t* q;
    (void)ctx;
    for (q = jqm_all; q; q = q->next) {
        if (q->rt != rt || q->dead)
            continue;
        q->dead = 1;
        jq_cancel(q->store);
        jqm_req_forget(rt, q->batch);
        jqm_req_forget(rt, q->head);
        jqm_req_forget(rt, q->closers);
        if (q->held) {
            q->held = 0;
            dyn_net_reactor_release_rt(rt);
        }
    }
    for (pp = &jqm_rts; *pp; pp = &(*pp)->next)
        if (*pp == h) {
            *pp = h->next;
            break;
        }
    free(h);
    dyn_net_reactor_weak_drop(rt);
}

static int jqm_rt_arm(JSRuntime* rt)
{
    jqm_rt_t* h;
    for (h = jqm_rts; h; h = h->next)
        if (h->rt == rt)
            return 0;
    h = malloc(sizeof(*h));
    if (!h)
        return -1;
    h->rt = rt;
    if (JS_AddShutdownSweep(rt, jqm_rt_sweep, h) < 0) {
        free(h);
        return -1;
    }
    h->next = jqm_rts;
    jqm_rts = h;
    dyn_net_reactor_weak_hold();
    return 0;
}

static int jqm_put(JSContext* ctx, JSValueConst obj, const char* name, JSValue v)
{
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValueStr(ctx, obj, name, v, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static int jqm_put_int(JSContext* ctx, JSValueConst obj, const char* name, int64_t v)
{
    return jqm_put(ctx, obj, name, JS_NewInt64(ctx, v));
}

static JSValue jqm_text(JSContext* ctx, const char* s, size_t len)
{
    return s ? JS_NewStringLen(ctx, s, len) : JS_NULL;
}

JSValue jqm_job(JSContext* ctx, const jq_row_t* row, int dead)
{
    JSValue o = JS_NewObject(ctx), payload;
    if (JS_IsException(o))
        return o;
    if (jqm_put_int(ctx, o, "id", row->id) || jqm_put_int(ctx, o, "token", row->token))
        goto fail;
    payload = row->binary ? dyn_nat_u8_copy(ctx, (const uint8_t*)row->payload, row->payload_len)
                          : jqm_text(ctx, row->payload, row->payload_len);
    if (jqm_put(ctx, o, "payload", payload) || jqm_put_int(ctx, o, "attempts", row->attempts)
        || jqm_put_int(ctx, o, "maxAttempts", row->max_attempts) || jqm_put_int(ctx, o, "priority", row->priority)
        || jqm_put(ctx, o, "key", jqm_text(ctx, row->key, row->key_len)))
        goto fail;
    if (dead ? jqm_put(ctx, o, "error", jqm_text(ctx, row->error, row->error_len)) || jqm_put_int(ctx, o, "diedAt", row->at)
             : jqm_put_int(ctx, o, "leaseUntil", row->at))
        goto fail;
    return o;
fail:
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static JSValue jqm_jobs(JSContext* ctx, const jq_op_t* op)
{
    JSValue a = JS_NewArray(ctx);
    size_t i;
    if (JS_IsException(a))
        return a;
    for (i = 0; i < op->nrows; i++) {
        JSValue o = jqm_job(ctx, &op->rows[i], op->kind == JQ_DEAD);
        if (JS_IsException(o) || JS_DefinePropertyValueUint32(ctx, a, (uint32_t)i, o, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, a);
            return JS_EXCEPTION;
        }
    }
    return a;
}

static JSValue jqm_info(JSContext* ctx, const jq_row_t* row)
{
    static const char* const states[JQ_NSTATES] = { "waiting", "delayed", "active", "dead" };
    JSValue o = JS_NewObject(ctx), payload;
    int state = row->state >= 0 && row->state < JQ_NSTATES ? row->state : JQ_DEADLETTER;
    if (JS_IsException(o))
        return o;
    if (jqm_put_int(ctx, o, "id", row->id) || jqm_put(ctx, o, "state", JS_NewString(ctx, states[state])))
        goto fail;
    payload = row->binary ? dyn_nat_u8_copy(ctx, (const uint8_t*)row->payload, row->payload_len)
                          : jqm_text(ctx, row->payload, row->payload_len);
    if (jqm_put(ctx, o, "payload", payload) || jqm_put_int(ctx, o, "attempts", row->attempts)
        || jqm_put_int(ctx, o, "maxAttempts", row->max_attempts) || jqm_put_int(ctx, o, "priority", row->priority)
        || jqm_put(ctx, o, "key", jqm_text(ctx, row->key, row->key_len)) || jqm_put_int(ctx, o, "at", row->at)
        || jqm_put(ctx, o, "error", jqm_text(ctx, row->error, row->error_len)))
        goto fail;
    return o;
fail:
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static JSValue jqm_result(JSContext* ctx, const jqm_req_t* r)
{
    const jq_op_t* op = &r->op;
    JSValue o;
    if (r->close)
        return JS_UNDEFINED;
    if (r->status)
        return JS_ThrowInternalError(ctx, "JobQueue: %s", op->err);
    switch (op->kind) {
    case JQ_LEASE:
    case JQ_DEAD:
        return jqm_jobs(ctx, op);
    case JQ_COMPLETE:
    case JQ_EXTEND:
    case JQ_RETRY:
    case JQ_REMOVE:
    case JQ_RELEASE:
    case JQ_UNREPEAT:
        return JS_NewBool(ctx, op->result > 0);
    case JQ_GET:
        return op->nrows ? jqm_info(ctx, &op->rows[0]) : JS_NULL;
    case JQ_REPEAT:
        o = JS_NewObject(ctx);
        if (!JS_IsException(o) && jqm_put_int(ctx, o, "next", op->result)) {
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
        return o;
    case JQ_PURGE:
        return JS_NewInt64(ctx, op->result);
    case JQ_FAIL:
        if (op->result == JQ_FAIL_STALE)
            return JS_NULL;
        return JS_NewString(ctx, op->result == JQ_FAIL_RETRY ? "retry" : "dead");
    case JQ_ADD:
    case JQ_COUNTS:
        break;
    }
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (op->kind == JQ_ADD ? jqm_put_int(ctx, o, "id", op->result) || jqm_put(ctx, o, "added", JS_NewBool(ctx, op->added))
                           : jqm_put_int(ctx, o, "waiting", op->counts[JQ_READY])
                || jqm_put_int(ctx, o, "delayed", op->counts[JQ_DELAYED])
                || jqm_put_int(ctx, o, "active", op->counts[JQ_ACTIVE])
                || jqm_put_int(ctx, o, "dead", op->counts[JQ_DEADLETTER])) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static void jqm_settle(jqm_q_t* q, jqm_req_t* r)
{
    JSContext* ctx = r->ctx;
    JSValue v, ret;
    int bad = 0;
    if (r->role != JQW_NONE) {
        jqw_result(r);
        return;
    }
    v = jqm_result(ctx, r);
    if (JS_IsException(v)) {
        if (JS_HasUncatchableException(ctx))
            return;
        v = JS_GetException(ctx);
        bad = 1;
    }
    ret = JS_Call(ctx, bad ? r->reject : r->resolve, JS_UNDEFINED, 1, (JSValueConst*)&v);
    if (JS_IsException(ret) && !JS_HasUncatchableException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, v);
    if (!r->status && (r->op.kind == JQ_ADD ? r->op.added : r->op.kind == JQ_RETRY || r->op.kind == JQ_REPEAT)
        && !JS_HasUncatchableException(ctx))
        jqw_kick(ctx, q);
}

#define JQM_TX_BATCH 64

/* pool thread: touches the batch and the store only */
static void jqm_work(void* arg)
{
    jqm_q_t* q = arg;
    jqm_req_t* r = q->batch;
    while (r) {
        if (r->close) {
            jq_close(q->store);
            r = r->next;
        } else {
            jqm_req_t* reqs[JQM_TX_BATCH];
            jq_op_t* ops[JQM_TX_BATCH];
            int statuses[JQM_TX_BATCH];
            size_t n = 0, i;
            while (r && !r->close && n < JQM_TX_BATCH) {
                reqs[n] = r;
                ops[n] = &r->op;
                n++;
                r = r->next;
            }
            jq_run_batch(q->store, ops, statuses, n);
            for (i = 0; i < n; i++)
                reqs[i]->status = statuses[i];
        }
    }
}

static void jqm_pump(jqm_q_t* q);

static void jqm_finish_batch(jqm_q_t* q)
{
    jqm_req_t* r = q->batch;
    int was = q->pumping;
    q->batch = NULL;
    q->pumping = 1;
    while (r) {
        jqm_req_t* next = r->next;
        /* a pending interrupt stays in the context; the rest stay unsettled so no more script runs */
        if (!q->dead) {
            if (!JS_HasUncatchableException(r->ctx))
                jqm_settle(q, r);
            else if (r->role != JQW_NONE)
                jqw_dropped(r);
        }
        jqm_req_free(q->rt, r);
        r = next;
    }
    q->pumping = was;
}

static void jqm_done(void* arg)
{
    jqm_q_t* q = arg;
    jqm_finish_batch(q);
    jqm_pump(q);
}

/* holds the reactor while anything is queued; dyn_aio_offload may run work and done inline */
static void jqm_pump(jqm_q_t* q)
{
    if (q->pumping)
        return;
    q->pumping = 1;
    while (!q->dead && !q->batch && q->head) {
        jqm_req_t* last = q->head;
        int n;
        for (n = 1; n < JQM_BATCH && last->next; n++)
            last = last->next;
        q->batch = q->head;
        q->head = last->next;
        if (!q->head)
            q->tail = NULL;
        last->next = NULL;
        if (dyn_aio_offload(q->aio, jqm_work, jqm_done, q) < 0) {
            jqm_work(q);
            jqm_finish_batch(q);
        }
    }
    q->pumping = 0;
    if (q->batch || q->head)
        return;
    if (q->held) {
        q->held = 0;
        dyn_net_reactor_release_rt(q->rt);
    }
    if (q->orphan && !q->workers)
        jqm_destroy(q);
}

static void jqm_append(jqm_q_t* q, jqm_req_t* r)
{
    r->next = NULL;
    if (q->tail)
        q->tail->next = r;
    else
        q->head = r;
    q->tail = r;
}

/* holds the reactor for q: 0, or -1 with an exception pending */
static int jqm_hold(JSContext* ctx, jqm_q_t* q)
{
    if (!q->held) {
        if (jqm_rt_arm(q->rt) < 0 || dyn_net_on_reactor_free(jqm_reap) != 0) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        q->aio = dyn_net_reactor_acquire(ctx);
        if (!q->aio) {
            dyn_net_throw_no_reactor(ctx, "JobQueue");
            return -1;
        }
        q->held = 1;
    }
    return 0;
}

int jqm_enqueue(JSContext* ctx, jqm_q_t* q, jqm_req_t* r)
{
    if (jqm_hold(ctx, q))
        return -1;
    jqm_append(q, r);
    jqm_pump(q);
    return 0;
}

int jqm_cork(jqm_q_t* q)
{
    int was = q->pumping;
    q->pumping = 1;
    return was;
}

void jqm_uncork(jqm_q_t* q, int was)
{
    q->pumping = was;
    jqm_pump(q);
}

/* queues every deferred close() first and pumps once at the end, since the pump may destroy q */
void jqm_flush_closers(JSContext* ctx, jqm_q_t* q)
{
    jqm_req_t* r = q->closers;
    q->closers = NULL;
    while (r) {
        jqm_req_t* next = r->next;
        if (!jqm_hold(ctx, q)) {
            jqm_append(q, r);
        } else {
            if (!JS_HasUncatchableException(ctx)) {
                JSValue e = JS_GetException(ctx);
                JSValue cr = JS_Call(ctx, r->reject, JS_UNDEFINED, 1, (JSValueConst*)&e);
                JS_FreeValue(ctx, e);
                if (JS_IsException(cr) && !JS_HasUncatchableException(ctx))
                    JS_FreeValue(ctx, JS_GetException(ctx));
                JS_FreeValue(ctx, cr);
            }
            jqm_req_free(q->rt, r);
        }
        r = next;
    }
    if (q->head)
        jqm_pump(q);
    else
        jqm_idle_destroy(q);
}

/* takes r */
static JSValue jqm_submit(JSContext* ctx, jqm_q_t* q, jqm_req_t* r)
{
    JSValue funcs[2], promise;
    jqm_req_t** pp;
    promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        jqm_req_free(q->rt, r);
        return promise;
    }
    r->ctx = ctx;
    r->resolve = funcs[0];
    r->reject = funcs[1];
    /* script can still run after the shutdown sweep: nothing is queued then and the promise stays pending */
    if (q->dead) {
        jqm_req_free(q->rt, r);
        return promise;
    }
    if (r->close && q->workers) {
        for (pp = &q->closers; *pp; pp = &(*pp)->next) {
        }
        *pp = r;
        return promise;
    }
    if (!jqm_enqueue(ctx, q, r))
        return promise;
    jqm_req_free(q->rt, r);
    JS_FreeValue(ctx, promise);
    return JS_EXCEPTION;
}

jqm_req_t* jqm_req_new(JSContext* ctx, jq_kind_t kind)
{
    jqm_req_t* r = calloc(1, sizeof(*r));
    if (!r) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    r->resolve = r->reject = r->worker = JS_UNDEFINED;
    r->op.kind = kind;
    r->op.now = -1;
    return r;
}

/* called after every argument is read, since reading may run user code that closes the queue */
jqm_q_t* jqm_open_queue(JSContext* ctx, JSValueConst this_val)
{
    jqm_q_t* q = dyn_res_native(ctx, this_val, jqm_class_id);
    if (q && q->closing) {
        JS_ThrowTypeError(ctx, "JobQueue is closed");
        return NULL;
    }
    return q;
}

static JSValue jqm_run(JSContext* ctx, JSValueConst this_val, jqm_req_t* r)
{
    jqm_q_t* q = jqm_open_queue(ctx, this_val);
    if (!q) {
        jqm_req_free(JS_GetRuntime(ctx), r);
        return JS_EXCEPTION;
    }
    jqm_fill_policy(q, &r->op);
    return jqm_submit(ctx, q, r);
}

void jqm_fill_policy(const jqm_q_t* q, jq_op_t* op)
{
    op->backoff_ms = q->backoff_ms;
    op->backoff_max_ms = q->backoff_max_ms;
    op->jitter = q->jitter;
    if ((op->kind == JQ_ADD || op->kind == JQ_REPEAT) && !op->max_attempts)
        op->max_attempts = q->max_attempts;
    if (!op->lease_ms)
        op->lease_ms = q->lease_ms;
}

static char* jqm_copy(JSContext* ctx, const void* p, size_t n)
{
    char* c = malloc(n + 1);
    if (!c) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    if (n)
        memcpy(c, p, n);
    c[n] = 0;
    return c;
}

int jqm_opt_int(JSContext* ctx, JSValueConst opts, const char* name, const char* fn, int64_t lo, int64_t hi,
    int64_t* out)
{
    JSValue v;
    int rc;
    if (!JS_IsObject(opts))
        return 0;
    v = JS_GetPropertyStr(ctx, opts, name);
    if (JS_IsException(v))
        return -1;
    rc = dyn_arg_int_opt(ctx, v, fn, name, lo, hi, out);
    JS_FreeValue(ctx, v);
    return rc;
}

static int jqm_opt_flag(JSContext* ctx, JSValueConst opts, const char* name, const char* fn, int* out)
{
    return JS_IsObject(opts) ? dyn_opt_bool(ctx, opts, name, fn, out) : 0;
}

static size_t jqm_scrub(char* s, size_t n)
{
    size_t i, hits = 0;
    for (i = 0; i + 2 < n; i++)
        if ((unsigned char)s[i] == 0xED && (unsigned char)s[i + 1] >= 0xA0) {
            memcpy(s + i, "\xEF\xBF\xBD", 3);
            hits++;
        }
    return hits;
}

/* a string of 1..max bytes without NUL; *out is malloc'd and owned by the caller */
static int jqm_name(JSContext* ctx, JSValueConst v, const char* fn, const char* param, size_t max, char** out, size_t* len)
{
    size_t n;
    const char* s = dyn_arg_cstrlen(ctx, v, fn, param, &n);
    if (!s)
        return -1;
    if (!n || n > max || strlen(s) != n) {
        JS_ThrowRangeError(ctx, "%s: %s must be 1..%u bytes without NUL", fn, param, (unsigned)max);
        JS_FreeCString(ctx, s);
        return -1;
    }
    *out = jqm_copy(ctx, s, n);
    if (len)
        *len = n;
    JS_FreeCString(ctx, s);
    if (*out && jqm_scrub(*out, n)) {
        JS_ThrowRangeError(ctx, "%s: %s must not contain a lone surrogate", fn, param);
        free(*out);
        *out = NULL;
    }
    return *out ? 0 : -1;
}

/* copies the payload into r; called last, since no user code may run between reading the bytes and copying them */
static int jqm_payload(JSContext* ctx, jqm_req_t* r, JSValueConst v, const char* fn)
{
    const uint8_t* p;
    const char* owned;
    size_t n;
    if (dyn_arg_bytes(ctx, v, DYN_ARG_BYTESINPUT, fn, "payload", &p, &n, &owned))
        return -1;
    if (n > JQM_MAX_PAYLOAD)
        JS_ThrowRangeError(ctx, "%s: payload exceeds 1 MiB", fn);
    else
        r->data = jqm_copy(ctx, p, n);
    if (owned && r->data)
        jqm_scrub(r->data, n);
    r->op.binary = !owned;
    if (owned)
        JS_FreeCString(ctx, owned);
    if (!r->data)
        return -1;
    r->op.data = r->data;
    r->op.data_len = n;
    return 0;
}

/* cut to JQM_MAX_ERROR bytes on a character boundary and copied into r */
int jqm_error_text(JSContext* ctx, jqm_req_t* r, const char* s, size_t n)
{
    if (n > JQM_MAX_ERROR)
        for (n = JQM_MAX_ERROR; n && ((unsigned char)s[n] & 0xC0) == 0x80; n--) {
        }
    r->data = jqm_copy(ctx, s, n);
    if (!r->data)
        return -1;
    jqm_scrub(r->data, n);
    r->op.data = r->data;
    r->op.data_len = n;
    return 0;
}

static JSValue jqm_add(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "delayMs", "priority", "key", "maxAttempts" };
    static const char fn[] = "JobQueue.add";
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
    jqm_req_t* r;
    JSValue key;
    if (dyn_opts_bag(ctx, argc, argv, 1, keys, countof(keys), fn))
        return JS_EXCEPTION;
    r = jqm_req_new(ctx, JQ_ADD);
    if (!r)
        return JS_EXCEPTION;
    if (jqm_opt_int(ctx, opts, "delayMs", fn, 0, JQM_MAX_DELAY, &r->op.delay_ms)
        || jqm_opt_int(ctx, opts, "priority", fn, INT32_MIN, INT32_MAX, &r->op.priority)
        || jqm_opt_int(ctx, opts, "maxAttempts", fn, 1, 1000, &r->op.max_attempts))
        goto fail;
    if (JS_IsObject(opts)) {
        key = JS_GetPropertyStr(ctx, opts, "key");
        if (JS_IsException(key))
            goto fail;
        if (!JS_IsUndefined(key) && jqm_name(ctx, key, fn, "key", 512, &r->key, &r->op.key_len)) {
            JS_FreeValue(ctx, key);
            goto fail;
        }
        JS_FreeValue(ctx, key);
    }
    if (r->key && !strncmp(r->key, JQ_REPEAT_PREFIX, sizeof JQ_REPEAT_PREFIX - 1)) {
        JS_ThrowRangeError(ctx, "%s: keys starting \"" JQ_REPEAT_PREFIX "\" name repeat fires", fn);
        goto fail;
    }
    if (jqm_payload(ctx, r, argc > 0 ? argv[0] : JS_UNDEFINED, fn))
        goto fail;
    r->op.key = r->key;
    return jqm_run(ctx, this_val, r);
fail:
    jqm_req_free(JS_GetRuntime(ctx), r);
    return JS_EXCEPTION;
}

static JSValue jqm_lease(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "max", "leaseMs" };
    static const char fn[] = "JobQueue.lease";
    JSValueConst opts = argc > 0 ? argv[0] : JS_UNDEFINED;
    jqm_req_t* r;
    if (dyn_opts_bag(ctx, argc, argv, 0, keys, countof(keys), fn))
        return JS_EXCEPTION;
    r = jqm_req_new(ctx, JQ_LEASE);
    if (!r)
        return JS_EXCEPTION;
    r->op.limit = 1;
    if (jqm_opt_int(ctx, opts, "max", fn, 1, 1000, &r->op.limit)
        || jqm_opt_int(ctx, opts, "leaseMs", fn, 1, JQM_MAX_LEASE, &r->op.lease_ms)) {
        jqm_req_free(JS_GetRuntime(ctx), r);
        return JS_EXCEPTION;
    }
    return jqm_run(ctx, this_val, r);
}

static JSValue jqm_by_id(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const fns[] = { "JobQueue.get", "JobQueue.remove" };
    jqm_req_t* r = jqm_req_new(ctx, magic ? JQ_REMOVE : JQ_GET);
    if (!r)
        return JS_EXCEPTION;
    if (dyn_arg_int(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, fns[magic], "id", 1, DYN_ARG_SAFE_MAX, &r->op.id)) {
        jqm_req_free(JS_GetRuntime(ctx), r);
        return JS_EXCEPTION;
    }
    return jqm_run(ctx, this_val, r);
}

static JSValue jqm_repeat(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "timeZone", "priority", "maxAttempts" };
    static const char fn[] = "JobQueue.repeat";
    JSValueConst opts = argc > 3 ? argv[3] : JS_UNDEFINED;
    jqm_req_t* r;
    JSValue tz;
    int64_t every = 0;
    size_t n = 0;
    const char* expr;
    char why[120];
    if (dyn_opts_bag(ctx, argc, argv, 3, keys, countof(keys), fn))
        return JS_EXCEPTION;
    r = jqm_req_new(ctx, JQ_REPEAT);
    if (!r)
        return JS_EXCEPTION;
    if (jqm_name(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, fn, "name", JQ_NAME_MAX, &r->name, &r->op.name_len))
        goto fail;
    expr = dyn_arg_cstrlen(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, fn, "schedule", &n);
    if (!expr)
        goto fail;
    if (jq_schedule_check(expr, n, &every, why, sizeof why))
        JS_ThrowSyntaxError(ctx, "%s: %s", fn, why);
    else
        r->expr = jqm_copy(ctx, expr, n);
    JS_FreeCString(ctx, expr);
    if (!r->expr)
        goto fail;
    r->op.expr_len = n;
    if (jqm_opt_int(ctx, opts, "priority", fn, INT32_MIN, INT32_MAX, &r->op.priority)
        || jqm_opt_int(ctx, opts, "maxAttempts", fn, 1, 1000, &r->op.max_attempts))
        goto fail;
    if (JS_IsObject(opts)) {
        tz = JS_GetPropertyStr(ctx, opts, "timeZone");
        if (JS_IsException(tz))
            goto fail;
        if (!JS_IsUndefined(tz) && jqm_name(ctx, tz, fn, "timeZone", JQ_TZ_MAX, &r->tz, &r->op.tz_len)) {
            JS_FreeValue(ctx, tz);
            goto fail;
        }
        JS_FreeValue(ctx, tz);
    }
    if (!r->tz) {
        r->tz = jqm_copy(ctx, "UTC", 3);
        if (!r->tz)
            goto fail;
        r->op.tz_len = 3;
    }
    if (jqm_payload(ctx, r, argc > 2 ? argv[2] : JS_UNDEFINED, fn))
        goto fail;
    r->op.name = r->name;
    r->op.expr = r->expr;
    r->op.tz = r->tz;
    return jqm_run(ctx, this_val, r);
fail:
    jqm_req_free(JS_GetRuntime(ctx), r);
    return JS_EXCEPTION;
}

static JSValue jqm_unrepeat(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char fn[] = "JobQueue.unrepeat";
    jqm_req_t* r = jqm_req_new(ctx, JQ_UNREPEAT);
    if (!r)
        return JS_EXCEPTION;
    if (jqm_name(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, fn, "name", JQ_NAME_MAX, &r->name, &r->op.name_len)) {
        jqm_req_free(JS_GetRuntime(ctx), r);
        return JS_EXCEPTION;
    }
    r->op.name = r->name;
    return jqm_run(ctx, this_val, r);
}

enum { JQM_COMPLETE, JQM_EXTEND, JQM_FAIL, JQM_RETRY };

static JSValue jqm_on_job(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const fns[] = { "JobQueue.complete", "JobQueue.extend", "JobQueue.fail", "JobQueue.retry" };
    static const jq_kind_t kinds[] = { JQ_COMPLETE, JQ_EXTEND, JQ_FAIL, JQ_RETRY };
    static const char* const keys[] = { "retry", "delayMs" };
    const char* fn = fns[magic];
    jqm_req_t* r = jqm_req_new(ctx, kinds[magic]);
    if (!r)
        return JS_EXCEPTION;
    if (dyn_arg_int(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, fn, "id", 1, DYN_ARG_SAFE_MAX, &r->op.id))
        goto fail;
    if (magic != JQM_RETRY
        && dyn_arg_int(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, fn, "token", 1, DYN_ARG_SAFE_MAX, &r->op.token))
        goto fail;
    if (magic == JQM_EXTEND
        && dyn_arg_int_opt(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, fn, "leaseMs", 1, JQM_MAX_LEASE, &r->op.lease_ms))
        goto fail;
    if (magic == JQM_FAIL) {
        JSValueConst opts = argc > 3 ? argv[3] : JS_UNDEFINED;
        int again = 1;
        int64_t delay = -1;
        if (dyn_opts_bag(ctx, argc, argv, 3, keys, countof(keys), fn) || jqm_opt_flag(ctx, opts, "retry", fn, &again)
            || jqm_opt_int(ctx, opts, "delayMs", fn, 0, JQM_MAX_DELAY, &delay))
            goto fail;
        r->op.no_retry = !again;
        r->op.has_delay = delay >= 0;
        r->op.delay_ms = delay >= 0 ? delay : 0;
        if (argc > 2 && !JS_IsUndefined(argv[2])) {
            size_t n;
            const char* s = dyn_arg_cstrlen(ctx, argv[2], fn, "error", &n);
            if (!s)
                goto fail;
            again = jqm_error_text(ctx, r, s, n);
            JS_FreeCString(ctx, s);
            if (again)
                goto fail;
        }
    }
    return jqm_run(ctx, this_val, r);
fail:
    jqm_req_free(JS_GetRuntime(ctx), r);
    return JS_EXCEPTION;
}

static JSValue jqm_dead(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "limit", "after" };
    static const char fn[] = "JobQueue.dead";
    JSValueConst opts = argc > 0 ? argv[0] : JS_UNDEFINED;
    jqm_req_t* r;
    if (dyn_opts_bag(ctx, argc, argv, 0, keys, countof(keys), fn))
        return JS_EXCEPTION;
    r = jqm_req_new(ctx, JQ_DEAD);
    if (!r)
        return JS_EXCEPTION;
    r->op.limit = 100;
    if (jqm_opt_int(ctx, opts, "limit", fn, 1, 1000, &r->op.limit)
        || jqm_opt_int(ctx, opts, "after", fn, 0, DYN_ARG_SAFE_MAX, &r->op.after)) {
        jqm_req_free(JS_GetRuntime(ctx), r);
        return JS_EXCEPTION;
    }
    return jqm_run(ctx, this_val, r);
}

static JSValue jqm_purge(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "olderThanMs" };
    static const char fn[] = "JobQueue.purge";
    jqm_req_t* r;
    if (dyn_opts_bag(ctx, argc, argv, 0, keys, countof(keys), fn))
        return JS_EXCEPTION;
    r = jqm_req_new(ctx, JQ_PURGE);
    if (!r)
        return JS_EXCEPTION;
    if (jqm_opt_int(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "olderThanMs", fn, 0, DYN_ARG_SAFE_MAX, &r->op.older_ms)) {
        jqm_req_free(JS_GetRuntime(ctx), r);
        return JS_EXCEPTION;
    }
    return jqm_run(ctx, this_val, r);
}

static JSValue jqm_counts(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    jqm_req_t* r = jqm_req_new(ctx, JQ_COUNTS);
    (void)argc;
    (void)argv;
    return r ? jqm_run(ctx, this_val, r) : JS_EXCEPTION;
}

static JSValue jqm_resolved(JSContext* ctx)
{
    JSValue funcs[2], promise, ret, v = JS_UNDEFINED;
    promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise))
        return promise;
    ret = JS_Call(ctx, funcs[0], JS_UNDEFINED, 1, (JSValueConst*)&v);
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return promise;
}

static JSValue jqm_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    jqm_q_t* q;
    jqm_req_t* r;
    JSValue p;
    int was;
    (void)argc;
    (void)argv;
    if (!JS_GetOpaque2(ctx, this_val, jqm_class_id))
        return JS_EXCEPTION;
    q = dyn_res_peek(this_val, jqm_class_id);
    if (!q)
        return jqm_resolved(ctx);
    r = jqm_req_new(ctx, JQ_COUNTS);
    if (!r)
        return JS_EXCEPTION;
    r->close = 1;
    was = q->closing;
    q->closing = 1;
    p = jqm_submit(ctx, q, r);
    if (JS_IsException(p))
        q->closing = was;
    else
        jqw_stop_all(ctx, q);
    return p;
}

/* dispose callback: queued operations still run, the database closes after the last one */
static void jqm_dispose(void* native)
{
    jqm_q_t* q = native;
    q->orphan = q->closing = 1;
    jqm_idle_destroy(q);
}

static JSValue jqm_dispose_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    jqm_q_t* q = dyn_res_peek(this_val, jqm_class_id);
    (void)argc;
    (void)argv;
    if (q) {
        dyn_res_mark_closed(JS_GetRuntime(ctx), this_val, jqm_class_id);
        q->closing = 1;
        jqw_stop_all(ctx, q);
        jqm_dispose(q);
    }
    return JS_UNDEFINED;
}

static JSValue jqm_closed(JSContext* ctx, JSValueConst this_val)
{
    jqm_q_t* q;
    if (!JS_GetOpaque2(ctx, this_val, jqm_class_id))
        return JS_EXCEPTION;
    q = dyn_res_peek(this_val, jqm_class_id);
    return JS_NewBool(ctx, !q || q->closing);
}

static JSValue jqm_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "queue", "maxAttempts", "backoffMs", "backoffMaxMs", "jitter", "leaseMs",
        "busyTimeoutMs", "durable" };
    static const char fn[] = "JobQueue";
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED, pathv = argc > 0 ? argv[0] : JS_UNDEFINED;
    int64_t max_attempts = 5, backoff_ms = 1000, backoff_max_ms = 3600000, lease_ms = 30000, busy_ms = 5000;
    double jitter = 0.5;
    int durable = 0;
    char *path = NULL, *queue = NULL;
    jqm_q_t* q;
    JSValue v;

    if (dyn_opts_bag(ctx, argc, argv, 1, keys, countof(keys), fn))
        return JS_EXCEPTION;
    if (jqm_opt_int(ctx, opts, "maxAttempts", fn, 1, 1000, &max_attempts)
        || jqm_opt_int(ctx, opts, "backoffMs", fn, 0, JQM_MAX_LEASE, &backoff_ms)
        || jqm_opt_int(ctx, opts, "backoffMaxMs", fn, 0, JQM_MAX_DELAY, &backoff_max_ms)
        || jqm_opt_int(ctx, opts, "leaseMs", fn, 1, JQM_MAX_LEASE, &lease_ms)
        || jqm_opt_int(ctx, opts, "busyTimeoutMs", fn, 0, 60000, &busy_ms)
        || jqm_opt_flag(ctx, opts, "durable", fn, &durable))
        return JS_EXCEPTION;
    if (JS_IsObject(opts)) {
        v = JS_GetPropertyStr(ctx, opts, "jitter");
        if (JS_IsException(v))
            return v;
        if (!JS_IsUndefined(v) && (dyn_arg_num(ctx, v, fn, "jitter", &jitter) || jitter < 0 || jitter > 1)) {
            JS_FreeValue(ctx, v);
            return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowRangeError(ctx, "JobQueue: jitter must be 0..1");
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, opts, "queue");
        if (JS_IsException(v))
            return v;
        if (!JS_IsUndefined(v) && jqm_name(ctx, v, fn, "queue", 128, &queue, NULL)) {
            JS_FreeValue(ctx, v);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, v);
    }
    if (dyn_value_is_path(pathv)) {
        size_t n;
        /* borrowed: the bytes live in the Path object */
        const char* s = dyn_path_borrow(ctx, pathv, "path", &n);
        if (s)
            path = jqm_copy(ctx, s, n);
    } else if (jqm_name(ctx, pathv, fn, "path", 4096, &path, NULL)) {
        path = NULL;
    }
    if (!path)
        goto fail;
    q = calloc(1, sizeof(*q));
    if (q)
        q->store = jq_new(path, queue ? queue : "default", (int)busy_ms, durable);
    if (!q || !q->store) {
        free(q);
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    free(path);
    free(queue);
    q->rt = JS_GetRuntime(ctx);
    q->max_attempts = max_attempts;
    q->backoff_ms = backoff_ms;
    q->backoff_max_ms = backoff_max_ms;
    q->lease_ms = lease_ms;
    q->jitter = jitter;
    q->next = jqm_all;
    if (jqm_all)
        jqm_all->prev = q;
    jqm_all = q;
    return dyn_res_wrap(ctx, new_target, jqm_class_id, q, jqm_dispose);
fail:
    free(path);
    free(queue);
    return JS_EXCEPTION;
}

static const JSClassDef jqm_class = {
    "JobQueue",
    .finalizer = dyn_res_finalizer,
};

static const JSCFunctionListEntry jqm_proto[] = {
    JS_CFUNC_DEF("add", 1, jqm_add),
    JS_CFUNC_DEF("lease", 0, jqm_lease),
    JS_CFUNC_MAGIC_DEF("complete", 2, jqm_on_job, JQM_COMPLETE),
    JS_CFUNC_MAGIC_DEF("extend", 2, jqm_on_job, JQM_EXTEND),
    JS_CFUNC_MAGIC_DEF("fail", 2, jqm_on_job, JQM_FAIL),
    JS_CFUNC_MAGIC_DEF("retry", 1, jqm_on_job, JQM_RETRY),
    JS_CFUNC_DEF("dead", 0, jqm_dead),
    JS_CFUNC_DEF("purge", 0, jqm_purge),
    JS_CFUNC_DEF("counts", 0, jqm_counts),
    JS_CFUNC_MAGIC_DEF("get", 1, jqm_by_id, 0),
    JS_CFUNC_MAGIC_DEF("remove", 1, jqm_by_id, 1),
    JS_CFUNC_DEF("repeat", 3, jqm_repeat),
    JS_CFUNC_DEF("unrepeat", 1, jqm_unrepeat),
    JS_CFUNC_DEF("process", 1, jqw_process),
    JS_CFUNC_DEF("close", 0, jqm_close),
    JS_CFUNC_DEF("dispose", 0, jqm_dispose_method),
    JS_CFUNC_DEF("[Symbol.dispose]", 0, jqm_dispose_method),
    JS_CFUNC_DEF("[Symbol.asyncDispose]", 0, jqm_close),
    JS_CGETSET_DEF("closed", jqm_closed, NULL),
};

static int jqm_register(JSContext* ctx, JSModuleDef* m)
{
    if (jqw_init(ctx))
        return -1;
    return dyn_register_class(ctx, m, &jqm_class_id, &jqm_class, jqm_proto, countof(jqm_proto), jqm_ctor, "JobQueue");
}

int js_nat_init_jobqueue(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:jobqueue", jqm_register);
    if (!m)
        return -1;
    return JS_AddModuleExport(ctx, m, "JobQueue");
}

#endif

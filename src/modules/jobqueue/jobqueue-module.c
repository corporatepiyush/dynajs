#include "jobqueue-internal.h"
#include "core/dyn-harden.h"
#include "dyna-class.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_JOBQUEUE) && defined(CONFIG_SQLITE)

#define JQM_TX_BATCH 1024

enum {
    JQA_ID,
    JQA_TOKEN,
    JQA_PAYLOAD,
    JQA_ATTEMPTS,
    JQA_MAX_ATTEMPTS,
    JQA_PRIORITY,
    JQA_KEY,
    JQA_ERROR,
    JQA_DIED_AT,
    JQA_LEASE_UNTIL,
    JQA_STATE,
    JQA_AT,
    JQA_ADDED,
    JQA_WAITING,
    JQA_DELAYED,
    JQA_ACTIVE,
    JQA_DEAD,
    JQA_NEXT,
    JQA_NAME,
    JQA_SCHEDULE,
    JQA_TIME_ZONE,
    JQA_OK,
    JQA_DETAIL,
    JQA_BUSY,
    JQA_LOG,
    JQA_CHECKPOINTED,
    JQA_DELAY_MS,
    JQA_LEASE_MS,
    JQA_RETRY,
    JQA_MAX,
    JQA_LIMIT,
    JQA_AFTER,
    JQA_OLDER_THAN_MS,
    JQA_N
};

static const char* const jqm_atom_names[JQA_N] = {
    "id",
    "token",
    "payload",
    "attempts",
    "maxAttempts",
    "priority",
    "key",
    "error",
    "diedAt",
    "leaseUntil",
    "state",
    "at",
    "added",
    "waiting",
    "delayed",
    "active",
    "dead",
    "next",
    "name",
    "schedule",
    "timeZone",
    "ok",
    "detail",
    "busy",
    "log",
    "checkpointed",
    "delayMs",
    "leaseMs",
    "retry",
    "max",
    "limit",
    "after",
    "olderThanMs",
};

#define JQM_REQ_POOL_MAX 64u

// Per-runtime shutdown hook, cached property atoms, and request freelist; freed in jqm_rt_sweep.
typedef struct jqm_rt {
    struct jqm_rt* next;
    JSRuntime* rt;
    jqm_req_t* req_free;
    uint32_t req_free_n;
    JSAtom atoms[JQA_N];
    int atoms_ready;
} jqm_rt_t;

// Microtask handle that coalesces same-turn requests before dispatching a batch.
typedef struct {
    jqm_q_t* q;
} jqm_flush_t;

static JSClassID jqm_class_id;
static JSClassID jqm_flush_class_id;
static _Thread_local jqm_q_t* jqm_all;
static _Thread_local jqm_rt_t* jqm_rts;

static jqm_rt_t* jqm_rt_find(JSRuntime* rt)
{
    jqm_rt_t* h;
    for (h = jqm_rts; h; h = h->next)
        if (h->rt == rt)
            return h;
    return NULL;
}

void jqm_req_free(JSRuntime* rt, jqm_req_t* r)
{
    jqm_rt_t* h;
    JS_FreeValueRT(rt, r->resolve);
    JS_FreeValueRT(rt, r->reject);
    JS_FreeValueRT(rt, r->worker);
    jq_op_clear(&r->op);
    if (r->own_data)
        free(r->data);
    if (r->own_key)
        free(r->key);
    free(r->name);
    free(r->expr);
    free(r->tz);
    free(r->items);
    free(r->slots);
    free(r->in_arena);
    h = jqm_rt_find(rt);
    if (h && h->req_free_n < JQM_REQ_POOL_MAX) {
        r->next = h->req_free;
        h->req_free = r;
        h->req_free_n++;
        return;
    }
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
    if (q->orphan && !q->workers && !q->pumping && !q->batch && !q->head && !q->held && !q->flush_pending)
        jqm_destroy(q);
}

// The reactor is gone and its workers have finished, so no batch is running any more.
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
        if (q->orphan && !q->workers && !q->flush_pending)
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
    jqm_q_t *q, *next;
    jqm_req_t* fr;
    int i;
    (void)ctx;
    for (q = jqm_all; q; q = next) {
        next = q->next;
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
        if (q->is_memory && !q->batch && !q->pumping) {
            jqm_drop_list(rt, q->head);
            jqm_drop_list(rt, q->closers);
            q->head = q->tail = q->closers = NULL;
            jqm_idle_destroy(q);
        }
    }
    for (fr = h->req_free; fr;) {
        jqm_req_t* fnext = fr->next;
        free(fr);
        fr = fnext;
    }
    h->req_free = NULL;
    h->req_free_n = 0;
    for (i = 0; i < JQA_N; i++)
        if (h->atoms[i] != JS_ATOM_NULL)
            JS_FreeAtomRT(rt, h->atoms[i]);
    for (pp = &jqm_rts; *pp; pp = &(*pp)->next)
        if (*pp == h) {
            *pp = h->next;
            break;
        }
    free(h);
    dyn_net_reactor_weak_drop(rt);
}

static jqm_rt_t* jqm_rt_arm(JSRuntime* rt)
{
    jqm_rt_t* h;
    for (h = jqm_rts; h; h = h->next)
        if (h->rt == rt)
            return h;
    h = calloc(1, sizeof(*h));
    if (!h)
        return NULL;
    h->rt = rt;
    if (JS_AddShutdownSweep(rt, jqm_rt_sweep, h) < 0) {
        free(h);
        return NULL;
    }
    h->next = jqm_rts;
    jqm_rts = h;
    dyn_net_reactor_weak_hold();
    return h;
}

static const JSAtom* jqm_atoms(JSContext* ctx)
{
    jqm_rt_t* h = jqm_rt_arm(JS_GetRuntime(ctx));
    int i;
    if (!h) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    if (h->atoms_ready)
        return h->atoms;
    for (i = 0; i < JQA_N; i++) {
        if (h->atoms[i] == JS_ATOM_NULL) {
            h->atoms[i] = JS_NewAtomLen(ctx, jqm_atom_names[i], strlen(jqm_atom_names[i]));
            if (h->atoms[i] == JS_ATOM_NULL)
                return NULL;
        }
    }
    h->atoms_ready = 1;
    return h->atoms;
}

static int jqm_put_atom(JSContext* ctx, JSValueConst obj, JSAtom atom, JSValue v)
{
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValue(ctx, obj, atom, v, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static int jqm_put_i64(JSContext* ctx, JSValueConst obj, JSAtom atom, int64_t v)
{
    return jqm_put_atom(ctx, obj, atom, JS_NewInt64(ctx, v));
}

static JSValue jqm_text(JSContext* ctx, const char* s, size_t len)
{
    return s ? JS_NewStringLen(ctx, s, len) : JS_NULL;
}

static JSValue jqm_job_atoms(JSContext* ctx, const JSAtom* a, const jq_row_t* row, int dead)
{
    JSValue o = JS_NewObject(ctx), payload;
    if (JS_IsException(o))
        return o;
    if (jqm_put_i64(ctx, o, a[JQA_ID], row->id) || jqm_put_i64(ctx, o, a[JQA_TOKEN], row->token))
        goto fail;
    payload = row->binary ? dyn_nat_u8_copy(ctx, (const uint8_t*)row->payload, row->payload_len)
                          : jqm_text(ctx, row->payload, row->payload_len);
    if (jqm_put_atom(ctx, o, a[JQA_PAYLOAD], payload) || jqm_put_i64(ctx, o, a[JQA_ATTEMPTS], row->attempts)
        || jqm_put_i64(ctx, o, a[JQA_MAX_ATTEMPTS], row->max_attempts)
        || jqm_put_i64(ctx, o, a[JQA_PRIORITY], row->priority)
        || jqm_put_atom(ctx, o, a[JQA_KEY], jqm_text(ctx, row->key, row->key_len)))
        goto fail;
    if (dead ? jqm_put_atom(ctx, o, a[JQA_ERROR], jqm_text(ctx, row->error, row->error_len))
                || jqm_put_i64(ctx, o, a[JQA_DIED_AT], row->at)
             : jqm_put_i64(ctx, o, a[JQA_LEASE_UNTIL], row->at))
        goto fail;
    return o;
fail:
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

JSValue jqm_job(JSContext* ctx, const jq_row_t* row, int dead)
{
    const JSAtom* a = jqm_atoms(ctx);
    return a ? jqm_job_atoms(ctx, a, row, dead) : JS_EXCEPTION;
}

static JSValue jqm_jobs(JSContext* ctx, const jq_op_t* op)
{
    const JSAtom* a = op->nrows ? jqm_atoms(ctx) : NULL;
    JSValue arr;
    size_t i;
    if (op->nrows && !a)
        return JS_EXCEPTION;
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (i = 0; i < op->nrows; i++) {
        JSValue o = jqm_job_atoms(ctx, a, &op->rows[i], op->kind == JQ_DEAD);
        if (JS_IsException(o) || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, o, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue jqm_info_atoms(JSContext* ctx, const JSAtom* a, const jq_row_t* row)
{
    static const char* const states[JQ_NSTATES] = { "waiting", "delayed", "active", "dead" };
    static const size_t slens[JQ_NSTATES] = { 7, 7, 6, 4 };
    JSValue o = JS_NewObject(ctx), payload;
    int state = row->state >= 0 && row->state < JQ_NSTATES ? row->state : JQ_DEADLETTER;
    if (JS_IsException(o))
        return o;
    if (jqm_put_i64(ctx, o, a[JQA_ID], row->id)
        || jqm_put_atom(ctx, o, a[JQA_STATE], JS_NewStringLen(ctx, states[state], slens[state])))
        goto fail;
    payload = row->binary ? dyn_nat_u8_copy(ctx, (const uint8_t*)row->payload, row->payload_len)
                          : jqm_text(ctx, row->payload, row->payload_len);
    if (jqm_put_atom(ctx, o, a[JQA_PAYLOAD], payload) || jqm_put_i64(ctx, o, a[JQA_ATTEMPTS], row->attempts)
        || jqm_put_i64(ctx, o, a[JQA_MAX_ATTEMPTS], row->max_attempts)
        || jqm_put_i64(ctx, o, a[JQA_PRIORITY], row->priority)
        || jqm_put_atom(ctx, o, a[JQA_KEY], jqm_text(ctx, row->key, row->key_len))
        || jqm_put_i64(ctx, o, a[JQA_AT], row->at)
        || jqm_put_atom(ctx, o, a[JQA_ERROR], jqm_text(ctx, row->error, row->error_len)))
        goto fail;
    return o;
fail:
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static JSValue jqm_info(JSContext* ctx, const jq_row_t* row)
{
    const JSAtom* a = jqm_atoms(ctx);
    return a ? jqm_info_atoms(ctx, a, row) : JS_EXCEPTION;
}

static JSValue jqm_repeat_info(JSContext* ctx, const JSAtom* a, const jq_repeat_row_t* row)
{
    JSValue o = JS_NewObject(ctx), payload;
    if (JS_IsException(o))
        return o;
    if (jqm_put_atom(ctx, o, a[JQA_NAME], jqm_text(ctx, row->name, row->name_len))
        || jqm_put_atom(ctx, o, a[JQA_SCHEDULE], jqm_text(ctx, row->expr, row->expr_len))
        || jqm_put_atom(ctx, o, a[JQA_TIME_ZONE], jqm_text(ctx, row->tz, row->tz_len))
        || jqm_put_i64(ctx, o, a[JQA_NEXT], row->next)
        || jqm_put_i64(ctx, o, a[JQA_PRIORITY], row->priority)
        || jqm_put_i64(ctx, o, a[JQA_MAX_ATTEMPTS], row->max_attempts)) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    payload = row->binary ? dyn_nat_u8_copy(ctx, (const uint8_t*)row->payload, row->payload_len)
                          : jqm_text(ctx, row->payload, row->payload_len);
    if (jqm_put_atom(ctx, o, a[JQA_PAYLOAD], payload)) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue jqm_fail_str(JSContext* ctx, int res)
{
    if (res == JQ_FAIL_STALE)
        return JS_NULL;
    return res == JQ_FAIL_RETRY ? JS_NewStringLen(ctx, "retry", 5) : JS_NewStringLen(ctx, "dead", 4);
}

static JSValue jqm_result(JSContext* ctx, const jqm_req_t* r)
{
    const jq_op_t* op = &r->op;
    const JSAtom* a;
    JSValue o, arr;
    size_t i;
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
    case JQ_PURGE:
    case JQ_RETRY_DEAD:
        return JS_NewInt64(ctx, op->result);
    case JQ_FAIL:
        return jqm_fail_str(ctx, (int)op->result);
    case JQ_COMPLETE_MANY:
    case JQ_EXTEND_MANY:
    case JQ_REMOVE_MANY:
    case JQ_RETRY_MANY:
    case JQ_RELEASE_MANY:
        arr = JS_NewArray(ctx);
        if (JS_IsException(arr))
            return arr;
        for (i = 0; i < op->nitems; i++) {
            if (((i & 255u) == 255u && JS_CheckInterrupt(ctx))
                || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, JS_NewBool(ctx, op->item_res[i].result > 0),
                       JS_PROP_C_W_E)
                    < 0) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        }
        return arr;
    case JQ_FAIL_MANY:
        arr = JS_NewArray(ctx);
        if (JS_IsException(arr))
            return arr;
        for (i = 0; i < op->nitems; i++) {
            JSValue v;
            if ((i & 255u) == 255u && JS_CheckInterrupt(ctx)) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            v = jqm_fail_str(ctx, op->item_res[i].result);
            if (JS_IsException(v) || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, v, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        }
        return arr;
    case JQ_GET_MANY:
        a = op->nrows ? jqm_atoms(ctx) : NULL;
        if (op->nrows && !a)
            return JS_EXCEPTION;
        arr = JS_NewArray(ctx);
        if (JS_IsException(arr))
            return arr;
        for (i = 0; i < op->nrows; i++) {
            JSValue v;
            if ((i & 255u) == 255u && JS_CheckInterrupt(ctx)) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            v = op->rows[i].id > 0 ? jqm_info_atoms(ctx, a, &op->rows[i]) : JS_NULL;
            if (JS_IsException(v) || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, v, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        }
        return arr;
    case JQ_ADD_MANY:
        a = jqm_atoms(ctx);
        if (!a)
            return JS_EXCEPTION;
        arr = JS_NewArray(ctx);
        if (JS_IsException(arr))
            return arr;
        for (i = 0; i < op->nitems; i++) {
            if ((i & 255u) == 255u && JS_CheckInterrupt(ctx)) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            o = JS_NewObject(ctx);
            if (JS_IsException(o)) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            if (jqm_put_i64(ctx, o, a[JQA_ID], op->item_res[i].id)
                || jqm_put_atom(ctx, o, a[JQA_ADDED], JS_NewBool(ctx, op->item_res[i].added))) {
                JS_FreeValue(ctx, o);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, o, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        }
        return arr;
    case JQ_LIST_REPEATS:
        a = jqm_atoms(ctx);
        if (!a)
            return JS_EXCEPTION;
        arr = JS_NewArray(ctx);
        if (JS_IsException(arr))
            return arr;
        for (i = 0; i < op->nrepeats; i++) {
            JSValue v;
            if ((i & 255u) == 255u && JS_CheckInterrupt(ctx)) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            v = jqm_repeat_info(ctx, a, &op->repeats[i]);
            if (JS_IsException(v) || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, v, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        }
        return arr;
    case JQ_REPEAT:
    case JQ_ADD:
    case JQ_COUNTS:
    case JQ_VERIFY:
    case JQ_CHECKPOINT:
        break;
    }
    a = jqm_atoms(ctx);
    if (!a)
        return JS_EXCEPTION;
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (op->kind == JQ_REPEAT) {
        if (jqm_put_i64(ctx, o, a[JQA_NEXT], op->result))
            goto fail;
    } else if (op->kind == JQ_ADD) {
        if (jqm_put_i64(ctx, o, a[JQA_ID], op->result)
            || jqm_put_atom(ctx, o, a[JQA_ADDED], JS_NewBool(ctx, op->added)))
            goto fail;
    } else if (op->kind == JQ_COUNTS) {
        if (jqm_put_i64(ctx, o, a[JQA_WAITING], op->counts[JQ_READY])
            || jqm_put_i64(ctx, o, a[JQA_DELAYED], op->counts[JQ_DELAYED])
            || jqm_put_i64(ctx, o, a[JQA_ACTIVE], op->counts[JQ_ACTIVE])
            || jqm_put_i64(ctx, o, a[JQA_DEAD], op->counts[JQ_DEADLETTER]))
            goto fail;
    } else if (op->kind == JQ_VERIFY) {
        if (jqm_put_atom(ctx, o, a[JQA_OK], JS_NewBool(ctx, op->verify_ok))
            || jqm_put_atom(ctx, o, a[JQA_DETAIL], JS_NewString(ctx, op->verify_detail)))
            goto fail;
    } else {
        if (jqm_put_atom(ctx, o, a[JQA_BUSY], JS_NewBool(ctx, op->ckpt_busy))
            || jqm_put_i64(ctx, o, a[JQA_LOG], op->ckpt_log)
            || jqm_put_i64(ctx, o, a[JQA_CHECKPOINTED], op->ckpt_done))
            goto fail;
    }
    return o;
fail:
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static int jqm_should_kick(const jqm_req_t* r)
{
    if (r->status || r->close)
        return 0;
    switch (r->op.kind) {
    case JQ_ADD:
    case JQ_ADD_MANY:
    case JQ_RETRY_MANY:
    case JQ_FAIL_MANY:
        return r->op.added != 0;
    case JQ_RETRY:
    case JQ_RETRY_DEAD:
        return r->op.result > 0;
    case JQ_REPEAT:
        return 1;
    case JQ_FAIL:
        return r->op.result == JQ_FAIL_RETRY;
    case JQ_LEASE:
    case JQ_COMPLETE:
    case JQ_EXTEND:
    case JQ_DEAD:
    case JQ_PURGE:
    case JQ_COUNTS:
    case JQ_GET:
    case JQ_REMOVE:
    case JQ_RELEASE:
    case JQ_UNREPEAT:
    case JQ_COMPLETE_MANY:
    case JQ_EXTEND_MANY:
    case JQ_REMOVE_MANY:
    case JQ_GET_MANY:
    case JQ_RELEASE_MANY:
    case JQ_LIST_REPEATS:
    case JQ_VERIFY:
    case JQ_CHECKPOINT:
        return 0;
    }
    return 0;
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
    if (jqm_should_kick(r) && !JS_HasUncatchableException(ctx))
        jqw_kick(ctx, q);
}

// Separate frame so single-op calls skip zeroing JQM_TX_BATCH stack buffers.
static __attribute__((noinline)) void jqm_work_multi(jqm_q_t* q, jqm_req_t** pr)
{
    jqm_req_t* reqs[JQM_TX_BATCH];
    jq_op_t* ops[JQM_TX_BATCH];
    int statuses[JQM_TX_BATCH];
    jqm_req_t* r = *pr;
    size_t n = 0, i;
    while (r && !r->close && r->op.kind != JQ_CHECKPOINT && n < JQM_TX_BATCH) {
        reqs[n] = r;
        ops[n] = &r->op;
        n++;
        r = r->next;
    }
    jq_run_batch(q->store, ops, statuses, n);
    for (i = 0; i < n; i++)
        reqs[i]->status = statuses[i];
    *pr = r;
}

// Pool thread (or inline on :memory:): touches the batch and the store only.
static void jqm_work(void* arg)
{
    jqm_q_t* q = arg;
    jqm_req_t* r = q->batch;
    while (r) {
        if (r->close) {
            jq_close(q->store);
            r = r->next;
        } else if (r->op.kind == JQ_CHECKPOINT || !r->next || r->next->close || r->next->op.kind == JQ_CHECKPOINT) {
            r->status = jq_run(q->store, &r->op);
            r = r->next;
        } else {
            jqm_work_multi(q, &r);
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
        // A pending interrupt stays in the context; the rest stay unsettled so no more script runs.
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

static void jqm_drop_pending(jqm_q_t* q)
{
    jqm_req_t* r = q->head;
    q->head = q->tail = NULL;
    while (r) {
        jqm_req_t* next = r->next;
        if (r->role != JQW_NONE)
            jqw_dropped(r);
        jqm_req_free(q->rt, r);
        r = next;
    }
    if (!q->batch && !q->head && !q->pumping && !q->flush_pending) {
        if (q->held) {
            q->held = 0;
            dyn_net_reactor_release_rt(q->rt);
        }
        jqm_idle_destroy(q);
    }
}

// Holds the reactor while disk work is queued; :memory: and disk cache hits run inline on the microtask turn.
static void jqm_pump(jqm_q_t* q)
{
    if (q->pumping)
        return;
    q->pumping = 1;
    while (!q->dead && !q->batch && q->head) {
        jqm_req_t* last;
        int n;
        if (q->workers)
            jqw_before_flush(q->head->ctx, q);
        if (JS_HasUncatchableException(q->head->ctx)) {
            jqm_req_t* r = q->head;
            q->head = q->tail = NULL;
            while (r) {
                jqm_req_t* next = r->next;
                if (r->role != JQW_NONE)
                    jqw_dropped(r);
                jqm_req_free(q->rt, r);
                r = next;
            }
            break;
        }
        if (!q->is_memory && !q->head->close && jq_try_fast_read(q->store, &q->head->op)) {
            jqm_req_t* r = q->head;
            q->head = r->next;
            if (!q->head)
                q->tail = NULL;
            r->next = NULL;
            r->status = 0;
            jqm_settle(q, r);
            jqm_req_free(q->rt, r);
            continue;
        }
        last = q->head;
        for (n = 1; n < JQM_BATCH && last->next; n++)
            last = last->next;
        q->batch = q->head;
        q->head = last->next;
        if (!q->head)
            q->tail = NULL;
        last->next = NULL;
        if (q->is_memory || dyn_aio_offload(q->aio, jqm_work, jqm_done, q) < 0) {
            jqm_work(q);
            jqm_finish_batch(q);
        }
    }
    if (q->dead && !q->batch) {
        jqm_drop_list(q->rt, q->head);
        jqm_drop_list(q->rt, q->closers);
        q->head = q->tail = q->closers = NULL;
    }
    q->pumping = 0;
    if (q->batch || q->head)
        return;
    if (q->held) {
        q->held = 0;
        dyn_net_reactor_release_rt(q->rt);
    }
    if (!q->flush_pending && q->orphan && !q->workers)
        jqm_destroy(q);
}

static void jqm_flush_finalizer(JSRuntime* rt, JSValue val)
{
    jqm_flush_t* f = JS_GetOpaque(val, jqm_flush_class_id);
    if (!f)
        return;
    if (f->q) {
        jqm_q_t* q = f->q;
        f->q = NULL;
        q->flush_pending = 0;
        if (q->dead && !q->batch && !q->pumping) {
            jqm_drop_list(rt, q->head);
            jqm_drop_list(rt, q->closers);
            q->head = q->tail = q->closers = NULL;
        }
        jqm_idle_destroy(q);
    }
    js_free_rt(rt, f);
}

static const JSClassDef jqm_flush_class = {
    "JobQueueFlush",
    .finalizer = jqm_flush_finalizer,
};

static JSValue jqm_flush_react(JSContext* ctx, JSValueConst obj, int magic, int is_reject, JSValueConst arg)
{
    jqm_flush_t* f = JS_GetOpaque(obj, jqm_flush_class_id);
    jqm_q_t* q;
    (void)magic;
    (void)is_reject;
    (void)arg;
    if (!f || !f->q)
        return JS_UNDEFINED;
    q = f->q;
    f->q = NULL;
    q->flush_pending = 0;
    if (q->dead) {
        if (!q->batch && !q->pumping) {
            jqm_drop_list(q->rt, q->head);
            jqm_drop_list(q->rt, q->closers);
            q->head = q->tail = q->closers = NULL;
        }
        jqm_idle_destroy(q);
        return JS_UNDEFINED;
    }
    if (JS_HasUncatchableException(ctx)) {
        jqm_drop_pending(q);
        return JS_EXCEPTION;
    }
    jqm_pump(q);
    return JS_HasUncatchableException(ctx) ? JS_EXCEPTION : JS_UNDEFINED;
}

static int jqm_schedule_flush(JSContext* ctx, jqm_q_t* q)
{
    JSValue obj;
    jqm_flush_t* f;
    if (q->flush_pending)
        return 0;
    obj = JS_NewObjectProtoClass(ctx, JS_NULL, jqm_flush_class_id);
    if (JS_IsException(obj))
        return -1;
    f = js_mallocz(ctx, sizeof(*f));
    if (!f) {
        JS_FreeValue(ctx, obj);
        return -1;
    }
    f->q = q;
    JS_SetOpaque(obj, f);
    q->flush_pending = 1;
    if (JS_EnqueueReaction(ctx, obj, JS_UNDEFINED, 0) < 0) {
        f->q = NULL;
        q->flush_pending = 0;
        JS_FreeValue(ctx, obj);
        return -1;
    }
    JS_FreeValue(ctx, obj);
    return 0;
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

// Holds the reactor for disk queues: 0, or -1 with an exception pending.
static int jqm_hold(JSContext* ctx, jqm_q_t* q)
{
    if (!q->held) {
        if (!jqm_rt_arm(q->rt) || dyn_net_on_reactor_free(jqm_reap) != 0) {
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
    int acquired = 0;
    if (q->is_memory) {
        if (!jqm_rt_arm(q->rt)) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    } else {
        int was_held = q->held;
        if (jqm_hold(ctx, q))
            return -1;
        acquired = !was_held;
    }
    if (!q->pumping && !q->batch && !q->flush_pending) {
        if (jqm_schedule_flush(ctx, q) < 0) {
            if (acquired && !q->head && !q->batch && q->held) {
                q->held = 0;
                dyn_net_reactor_release_rt(q->rt);
            }
            return -1;
        }
    }
    jqm_append(q, r);
    return 0;
}

// Queues every deferred close() first and pumps once at the end, since the pump may destroy q.
void jqm_flush_closers(JSContext* ctx, jqm_q_t* q)
{
    jqm_req_t* r = q->closers;
    q->closers = NULL;
    while (r) {
        jqm_req_t* next = r->next;
        int fail;
        if (q->is_memory) {
            fail = !jqm_rt_arm(q->rt);
            if (fail)
                JS_ThrowOutOfMemory(ctx);
        } else {
            fail = jqm_hold(ctx, q);
        }
        if (!fail) {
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
    if (q->head && !q->flush_pending)
        jqm_pump(q);
    else
        jqm_idle_destroy(q);
}

// Takes r.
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
    // Script can still run after the shutdown sweep: nothing is queued then and the promise stays pending.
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
    jqm_rt_t* h = jqm_rt_find(JS_GetRuntime(ctx));
    jqm_req_t* r;
    if (h && h->req_free) {
        r = h->req_free;
        h->req_free = r->next;
        h->req_free_n--;
    } else {
        r = malloc(sizeof(*r));
        if (!r) {
            JS_ThrowOutOfMemory(ctx);
            return NULL;
        }
    }
    memset(r, 0, offsetof(jqm_req_t, op.verify_detail));
    r->op.verify_detail[0] = 0;
    r->op.err[0] = 0;
    r->resolve = r->reject = r->worker = JS_UNDEFINED;
    r->op.kind = kind;
    r->op.now = -1;
    return r;
}

// Called after every argument is read, since reading may run user code that closes the queue.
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
    if ((op->kind == JQ_ADD || op->kind == JQ_ADD_MANY || op->kind == JQ_REPEAT) && !op->max_attempts)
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

static char* jqm_req_copy(JSContext* ctx, jqm_req_t* r, const void* p, size_t n, uint8_t* own)
{
    size_t avail = sizeof(r->inline_buf) - r->inline_used;
    if (n + 1 <= avail) {
        char* c = r->inline_buf + r->inline_used;
        if (n)
            memcpy(c, p, n);
        c[n] = 0;
        r->inline_used = (uint8_t)(r->inline_used + n + 1);
        *own = 0;
        return c;
    }
    *own = 1;
    return jqm_copy(ctx, p, n);
}

// Appends n bytes plus NUL to r->in_arena, tracking exact user bytes in *total_bytes.
static int jqm_in_arena_put(JSContext* ctx, jqm_req_t* r, size_t* total_bytes, const void* p, size_t n,
    size_t* out_off, const char* fn)
{
    size_t need;
    if (n > JQ_MANY_BYTES_MAX || *total_bytes > JQ_MANY_BYTES_MAX - n) {
        JS_ThrowRangeError(ctx, "%s: total batch size exceeds 64 MiB", fn);
        return -1;
    }
    if (n > SIZE_MAX - 1 || r->in_arena_len > SIZE_MAX - 1 - n) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    need = r->in_arena_len + n + 1;
    if (need > r->in_arena_cap) {
        size_t ncap = r->in_arena_cap ? r->in_arena_cap : 256;
        char* buf;
        while (ncap < need) {
            if (ncap > SIZE_MAX / 2) {
                ncap = need;
                break;
            }
            ncap *= 2;
        }
        buf = realloc(r->in_arena, ncap);
        if (!buf) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        r->in_arena = buf;
        r->in_arena_cap = ncap;
    }
    *out_off = r->in_arena_len + 1;
    if (n > 0)
        memcpy(r->in_arena + r->in_arena_len, p, n);
    r->in_arena[r->in_arena_len + n] = 0;
    r->in_arena_len = need;
    *total_bytes += n;
    return 0;
}

int jqm_opts_bag(JSContext* ctx, int argc, JSValueConst* argv, int idx, const char* const* keys, int nkeys, const char* fn)
{
    int is_arr;
    if (argc <= idx || JS_IsUndefined(argv[idx]))
        return 0;
    is_arr = JS_IsArray(ctx, argv[idx]);
    if (is_arr < 0)
        return -1;
    if (!JS_IsObject(argv[idx]) || JS_IsFunction(ctx, argv[idx]) || is_arr) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", fn);
        return -1;
    }
    return dyn_opts_strict(ctx, argv[idx], keys, nkeys);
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

static int jqm_opt_int_atom(JSContext* ctx, JSValueConst opts, JSAtom atom, const char* name, const char* fn,
    int64_t lo, int64_t hi, int64_t* out)
{
    JSValue v;
    int rc;
    if (!JS_IsObject(opts))
        return 0;
    v = JS_GetProperty(ctx, opts, atom);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    rc = dyn_arg_int_opt(ctx, v, fn, name, lo, hi, out);
    JS_FreeValue(ctx, v);
    return rc;
}

static int jqm_opt_flag(JSContext* ctx, JSValueConst opts, const char* name, const char* fn, int* out)
{
    return JS_IsObject(opts) ? dyn_opt_bool(ctx, opts, name, fn, out) : 0;
}

static int jqm_opt_flag_atom(JSContext* ctx, JSValueConst opts, JSAtom atom, const char* name, const char* fn, int* out)
{
    JSValue v;
    if (!JS_IsObject(opts))
        return 0;
    v = JS_GetProperty(ctx, opts, atom);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsBool(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "%s: %s must be a boolean", fn, name);
        return -1;
    }
    *out = JS_VALUE_GET_BOOL(v);
    return 0;
}

static size_t jqm_scrub(char* s, size_t n)
{
    size_t hits = 0;
    char *p = s, *end = n >= 3 ? s + n - 2 : s;
    while (p < end) {
        char* q = memchr(p, 0xED, (size_t)(end - p));
        if (!q)
            break;
        if ((unsigned char)q[1] >= 0xA0) {
            memcpy(q, "\xEF\xBF\xBD", 3);
            hits++;
            p = q + 3;
        } else {
            p = q + 1;
        }
    }
    return hits;
}

// String of 1..max bytes without NUL; *out is malloc'd and owned by the caller.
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

// String of 1..max bytes without NUL stored into r->inline_buf when small, else heap-owned via *own.
static int jqm_req_name(JSContext* ctx, jqm_req_t* r, JSValueConst v, const char* fn, const char* param, size_t max,
    char** out, size_t* len, uint8_t* own)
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
    *out = jqm_req_copy(ctx, r, s, n, own);
    if (len)
        *len = n;
    JS_FreeCString(ctx, s);
    if (*out && jqm_scrub(*out, n)) {
        JS_ThrowRangeError(ctx, "%s: %s must not contain a lone surrogate", fn, param);
        if (*own)
            free(*out);
        *out = NULL;
        *own = 0;
    }
    return *out ? 0 : -1;
}

// Copies the payload into r; called last so no user code runs between reading and copying.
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
        r->data = jqm_req_copy(ctx, r, p, n, &r->own_data);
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

// Cut to JQM_MAX_ERROR bytes on a character boundary and copied into r.
int jqm_error_text(JSContext* ctx, jqm_req_t* r, const char* s, size_t n)
{
    if (n > JQM_MAX_ERROR)
        for (n = JQM_MAX_ERROR; n && ((unsigned char)s[n] & 0xC0) == 0x80; n--) {
        }
    r->data = jqm_req_copy(ctx, r, s, n, &r->own_data);
    if (!r->data)
        return -1;
    jqm_scrub(r->data, n);
    r->op.data = r->data;
    r->op.data_len = n;
    return 0;
}

static int jqm_array_len(JSContext* ctx, JSValueConst v, const char* fn, const char* param, size_t* out_len)
{
    int is_arr = JS_IsArray(ctx, v);
    int64_t len = 0;
    if (is_arr < 0)
        return -1;
    if (!is_arr) {
        JS_ThrowTypeError(ctx, "%s: %s must be an array", fn, param);
        return -1;
    }
    if (dyn_js_len(ctx, v, &len))
        return -1;
    if (len < 0 || (uint64_t)len > JQ_MANY_MAX) {
        JS_ThrowRangeError(ctx, "%s: %s length must be 0..%u", fn, param, JQ_MANY_MAX);
        return -1;
    }
    *out_len = (size_t)len;
    return 0;
}

static JSValue jqm_add(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "delayMs", "priority", "key", "maxAttempts" };
    static const char fn[] = "JobQueue.add";
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
    const JSAtom* a = NULL;
    jqm_req_t* r;
    if (jqm_opts_bag(ctx, argc, argv, 1, keys, countof(keys), fn))
        return JS_EXCEPTION;
    if (JS_IsObject(opts)) {
        a = jqm_atoms(ctx);
        if (!a)
            return JS_EXCEPTION;
    }
    r = jqm_req_new(ctx, JQ_ADD);
    if (!r)
        return JS_EXCEPTION;
    if (a) {
        JSValue key;
        if (jqm_opt_int_atom(ctx, opts, a[JQA_DELAY_MS], "delayMs", fn, 0, JQM_MAX_DELAY, &r->op.delay_ms)
            || jqm_opt_int_atom(ctx, opts, a[JQA_PRIORITY], "priority", fn, INT32_MIN, INT32_MAX, &r->op.priority)
            || jqm_opt_int_atom(ctx, opts, a[JQA_MAX_ATTEMPTS], "maxAttempts", fn, 1, 1000, &r->op.max_attempts))
            goto fail;
        key = JS_GetProperty(ctx, opts, a[JQA_KEY]);
        if (JS_IsException(key))
            goto fail;
        if (!JS_IsUndefined(key)
            && jqm_req_name(ctx, r, key, fn, "key", 512, &r->key, &r->op.key_len, &r->own_key)) {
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

typedef struct {
    size_t data, key;
} jqm_item_offs_t;

static int jqm_add_item_payload(JSContext* ctx, jqm_req_t* r, size_t* total_bytes, JSValueConst v, const char* fn,
    jq_item_t* it, size_t* out_off)
{
    const uint8_t* p;
    const char* owned;
    size_t n;
    int rc;
    if (dyn_arg_bytes(ctx, v, DYN_ARG_BYTESINPUT, fn, "payload", &p, &n, &owned))
        return -1;
    if (n > JQM_MAX_PAYLOAD) {
        if (owned)
            JS_FreeCString(ctx, owned);
        JS_ThrowRangeError(ctx, "%s: payload exceeds 1 MiB", fn);
        return -1;
    }
    rc = jqm_in_arena_put(ctx, r, total_bytes, p, n, out_off, fn);
    if (!rc && owned)
        jqm_scrub(r->in_arena + (*out_off - 1), n);
    it->binary = !owned;
    it->data_len = n;
    if (owned)
        JS_FreeCString(ctx, owned);
    return rc;
}

static JSValue jqm_add_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "payload", "delayMs", "priority", "key", "maxAttempts" };
    static const char fn[] = "JobQueue.addMany";
    jqm_item_offs_t stack_offs[64];
    jqm_item_offs_t* offs = stack_offs;
    const JSAtom* a;
    jqm_req_t* r;
    size_t len = 0, i, total_bytes = 0;
    if (jqm_array_len(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, fn, "jobs", &len))
        return JS_EXCEPTION;
    a = len > 0 ? jqm_atoms(ctx) : NULL;
    if (len > 0 && !a)
        return JS_EXCEPTION;
    r = jqm_req_new(ctx, JQ_ADD_MANY);
    if (!r)
        return JS_EXCEPTION;
    if (len > 0) {
        r->items = calloc(len, sizeof(*r->items));
        if (!r->items) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        if (len > 64) {
            offs = calloc(len, sizeof(*offs));
            if (!offs) {
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
        } else {
            memset(stack_offs, 0, len * sizeof(*stack_offs));
        }
    }
    for (i = 0; i < len; i++) {
        JSValue el;
        jq_item_t* it = &r->items[i];
        int is_arr;
        if ((i & 63u) == 63u && JS_CheckInterrupt(ctx))
            goto fail;
        el = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
        if (JS_IsException(el))
            goto fail;
        if (JS_IsString(el) || JS_GetBufferKind(el) != JS_BUFFER_KIND_NONE) {
            int rc = jqm_add_item_payload(ctx, r, &total_bytes, el, fn, it, &offs[i].data);
            JS_FreeValue(ctx, el);
            if (rc)
                goto fail;
            continue;
        }
        is_arr = JS_IsArray(ctx, el);
        if (is_arr < 0) {
            JS_FreeValue(ctx, el);
            goto fail;
        }
        if (JS_IsObject(el) && !JS_IsFunction(ctx, el) && !is_arr) {
            JSValue kv, pv;
            int bad = dyn_opts_strict(ctx, el, keys, (int)countof(keys))
                || jqm_opt_int_atom(ctx, el, a[JQA_DELAY_MS], "delayMs", fn, 0, JQM_MAX_DELAY, &it->delay_ms)
                || jqm_opt_int_atom(ctx, el, a[JQA_PRIORITY], "priority", fn, INT32_MIN, INT32_MAX, &it->priority)
                || jqm_opt_int_atom(ctx, el, a[JQA_MAX_ATTEMPTS], "maxAttempts", fn, 1, 1000, &it->max_attempts);
            if (bad) {
                JS_FreeValue(ctx, el);
                goto fail;
            }
            kv = JS_GetProperty(ctx, el, a[JQA_KEY]);
            if (JS_IsException(kv)) {
                JS_FreeValue(ctx, el);
                goto fail;
            }
            if (!JS_IsUndefined(kv)) {
                size_t kn = 0;
                const char* ks = dyn_arg_cstrlen(ctx, kv, fn, "key", &kn);
                if (!ks) {
                    JS_FreeValue(ctx, kv);
                    JS_FreeValue(ctx, el);
                    goto fail;
                }
                if (!kn || kn > 512 || strlen(ks) != kn) {
                    JS_FreeCString(ctx, ks);
                    JS_FreeValue(ctx, kv);
                    JS_FreeValue(ctx, el);
                    JS_ThrowRangeError(ctx, "%s: key must be 1..512 bytes without NUL", fn);
                    goto fail;
                }
                if (dyn_wtf8_has_surrogate(ks, kn)) {
                    JS_FreeCString(ctx, ks);
                    JS_FreeValue(ctx, kv);
                    JS_FreeValue(ctx, el);
                    JS_ThrowRangeError(ctx, "%s: key must not contain a lone surrogate", fn);
                    goto fail;
                }
                if (!strncmp(ks, JQ_REPEAT_PREFIX, sizeof JQ_REPEAT_PREFIX - 1)) {
                    JS_FreeCString(ctx, ks);
                    JS_FreeValue(ctx, kv);
                    JS_FreeValue(ctx, el);
                    JS_ThrowRangeError(ctx, "%s: keys starting \"" JQ_REPEAT_PREFIX "\" name repeat fires", fn);
                    goto fail;
                }
                bad = jqm_in_arena_put(ctx, r, &total_bytes, ks, kn, &offs[i].key, fn);
                JS_FreeCString(ctx, ks);
                if (bad) {
                    JS_FreeValue(ctx, kv);
                    JS_FreeValue(ctx, el);
                    goto fail;
                }
                it->key_len = kn;
            }
            JS_FreeValue(ctx, kv);
            pv = JS_GetProperty(ctx, el, a[JQA_PAYLOAD]);
            JS_FreeValue(ctx, el);
            if (JS_IsException(pv))
                goto fail;
            bad = jqm_add_item_payload(ctx, r, &total_bytes, pv, fn, it, &offs[i].data);
            JS_FreeValue(ctx, pv);
            if (bad)
                goto fail;
        } else {
            JS_FreeValue(ctx, el);
            JS_ThrowTypeError(ctx, "%s: each job must be a payload or an object", fn);
            goto fail;
        }
    }
    for (i = 0; i < len; i++) {
        r->items[i].data = offs[i].data ? r->in_arena + (offs[i].data - 1) : NULL;
        r->items[i].key = offs[i].key ? r->in_arena + (offs[i].key - 1) : NULL;
    }
    if (offs != stack_offs)
        free(offs);
    r->op.items = r->items;
    r->op.nitems = len;
    return jqm_run(ctx, this_val, r);
fail:
    if (offs != stack_offs)
        free(offs);
    jqm_req_free(JS_GetRuntime(ctx), r);
    return JS_EXCEPTION;
}

static JSValue jqm_lease(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "max", "leaseMs" };
    static const char fn[] = "JobQueue.lease";
    JSValueConst opts = argc > 0 ? argv[0] : JS_UNDEFINED;
    const JSAtom* a = NULL;
    jqm_req_t* r;
    if (jqm_opts_bag(ctx, argc, argv, 0, keys, countof(keys), fn))
        return JS_EXCEPTION;
    if (JS_IsObject(opts)) {
        a = jqm_atoms(ctx);
        if (!a)
            return JS_EXCEPTION;
    }
    r = jqm_req_new(ctx, JQ_LEASE);
    if (!r)
        return JS_EXCEPTION;
    r->op.limit = 1;
    if (a
        && (jqm_opt_int_atom(ctx, opts, a[JQA_MAX], "max", fn, 1, 1000, &r->op.limit)
            || jqm_opt_int_atom(ctx, opts, a[JQA_LEASE_MS], "leaseMs", fn, 1, JQM_MAX_LEASE, &r->op.lease_ms))) {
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

enum { JQM_MANY_GET, JQM_MANY_REMOVE, JQM_MANY_RETRY };

static JSValue jqm_ids_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const fns[] = { "JobQueue.getMany", "JobQueue.removeMany", "JobQueue.retryMany" };
    static const jq_kind_t kinds[] = { JQ_GET_MANY, JQ_REMOVE_MANY, JQ_RETRY_MANY };
    const char* fn = fns[magic];
    jqm_req_t* r;
    size_t len = 0, i;
    if (jqm_array_len(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, fn, "ids", &len))
        return JS_EXCEPTION;
    r = jqm_req_new(ctx, kinds[magic]);
    if (!r)
        return JS_EXCEPTION;
    if (len > 0) {
        r->items = calloc(len, sizeof(*r->items));
        if (!r->items) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
    }
    for (i = 0; i < len; i++) {
        JSValue el;
        int rc;
        if ((i & 63u) == 63u && JS_CheckInterrupt(ctx))
            goto fail;
        el = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
        if (JS_IsException(el))
            goto fail;
        rc = dyn_arg_int(ctx, el, fn, "id", 1, DYN_ARG_SAFE_MAX, &r->items[i].id);
        JS_FreeValue(ctx, el);
        if (rc)
            goto fail;
    }
    r->op.items = r->items;
    r->op.nitems = len;
    return jqm_run(ctx, this_val, r);
fail:
    jqm_req_free(JS_GetRuntime(ctx), r);
    return JS_EXCEPTION;
}

static int jqm_lease_item_head(JSContext* ctx, JSValueConst arr, size_t i, const JSAtom* a, const char* const* klist,
    int nk, const char* fn, jq_item_t* it, JSValue* out_el)
{
    JSValue el, iv, tv;
    int rc, is_arr;
    el = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
    if (JS_IsException(el))
        return -1;
    is_arr = JS_IsArray(ctx, el);
    if (is_arr < 0) {
        JS_FreeValue(ctx, el);
        return -1;
    }
    if (!JS_IsObject(el) || JS_IsFunction(ctx, el) || is_arr) {
        JS_FreeValue(ctx, el);
        JS_ThrowTypeError(ctx, "%s: each item must be an object", fn);
        return -1;
    }
    if (dyn_opts_strict(ctx, el, klist, nk)) {
        JS_FreeValue(ctx, el);
        return -1;
    }
    iv = JS_GetProperty(ctx, el, a[JQA_ID]);
    if (JS_IsException(iv)) {
        JS_FreeValue(ctx, el);
        return -1;
    }
    rc = dyn_arg_int(ctx, iv, fn, "id", 1, DYN_ARG_SAFE_MAX, &it->id);
    JS_FreeValue(ctx, iv);
    if (rc) {
        JS_FreeValue(ctx, el);
        return -1;
    }
    tv = JS_GetProperty(ctx, el, a[JQA_TOKEN]);
    if (JS_IsException(tv)) {
        JS_FreeValue(ctx, el);
        return -1;
    }
    rc = dyn_arg_int(ctx, tv, fn, "token", 1, DYN_ARG_SAFE_MAX, &it->token);
    JS_FreeValue(ctx, tv);
    if (rc) {
        JS_FreeValue(ctx, el);
        return -1;
    }
    *out_el = el;
    return 0;
}

enum { JQM_MANY_COMPLETE, JQM_MANY_EXTEND, JQM_MANY_FAIL };

static JSValue jqm_leases_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const fns[] = { "JobQueue.completeMany", "JobQueue.extendMany", "JobQueue.failMany" };
    static const jq_kind_t kinds[] = { JQ_COMPLETE_MANY, JQ_EXTEND_MANY, JQ_FAIL_MANY };
    static const char* const k_complete[] = { "id", "token" };
    static const char* const k_extend[] = { "id", "token", "leaseMs" };
    static const char* const k_fail[] = { "id", "token", "error", "retry", "delayMs" };
    const char* fn = fns[magic];
    size_t stack_offs[64];
    size_t* err_offs = stack_offs;
    const JSAtom* a;
    jqm_req_t* r;
    size_t len = 0, i, total_bytes = 0;
    if (jqm_array_len(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, fn, "items", &len))
        return JS_EXCEPTION;
    a = len > 0 ? jqm_atoms(ctx) : NULL;
    if (len > 0 && !a)
        return JS_EXCEPTION;
    r = jqm_req_new(ctx, kinds[magic]);
    if (!r)
        return JS_EXCEPTION;
    if (len > 0) {
        r->items = calloc(len, sizeof(*r->items));
        if (!r->items) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
    }
    if (magic == JQM_MANY_COMPLETE) {
        for (i = 0; i < len; i++) {
            JSValue el = JS_UNDEFINED;
            if ((i & 63u) == 63u && JS_CheckInterrupt(ctx))
                goto fail;
            if (jqm_lease_item_head(ctx, argv[0], i, a, k_complete, (int)countof(k_complete), fn, &r->items[i], &el))
                goto fail;
            JS_FreeValue(ctx, el);
        }
    } else if (magic == JQM_MANY_EXTEND) {
        for (i = 0; i < len; i++) {
            JSValue el = JS_UNDEFINED;
            jq_item_t* it = &r->items[i];
            int rc;
            if ((i & 63u) == 63u && JS_CheckInterrupt(ctx))
                goto fail;
            if (jqm_lease_item_head(ctx, argv[0], i, a, k_extend, (int)countof(k_extend), fn, it, &el))
                goto fail;
            rc = jqm_opt_int_atom(ctx, el, a[JQA_LEASE_MS], "leaseMs", fn, 1, JQM_MAX_LEASE, &it->lease_ms);
            JS_FreeValue(ctx, el);
            if (rc)
                goto fail;
        }
    } else {
        if (len > 64) {
            err_offs = calloc(len, sizeof(*err_offs));
            if (!err_offs) {
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
        } else if (len > 0) {
            memset(stack_offs, 0, len * sizeof(*stack_offs));
        }
        for (i = 0; i < len; i++) {
            JSValue el = JS_UNDEFINED, ev;
            jq_item_t* it = &r->items[i];
            int again = 1, rc;
            int64_t delay = -1;
            if ((i & 63u) == 63u && JS_CheckInterrupt(ctx))
                goto fail;
            if (jqm_lease_item_head(ctx, argv[0], i, a, k_fail, (int)countof(k_fail), fn, it, &el))
                goto fail;
            if (jqm_opt_flag_atom(ctx, el, a[JQA_RETRY], "retry", fn, &again)
                || jqm_opt_int_atom(ctx, el, a[JQA_DELAY_MS], "delayMs", fn, 0, JQM_MAX_DELAY, &delay)) {
                JS_FreeValue(ctx, el);
                goto fail;
            }
            it->no_retry = !again;
            it->has_delay = delay >= 0;
            it->delay_ms = delay >= 0 ? delay : 0;
            ev = JS_GetProperty(ctx, el, a[JQA_ERROR]);
            JS_FreeValue(ctx, el);
            if (JS_IsException(ev))
                goto fail;
            if (!JS_IsUndefined(ev)) {
                size_t en = 0;
                const char* es = dyn_arg_cstrlen(ctx, ev, fn, "error", &en);
                if (!es) {
                    JS_FreeValue(ctx, ev);
                    goto fail;
                }
                if (en > JQM_MAX_ERROR)
                    for (en = JQM_MAX_ERROR; en && ((unsigned char)es[en] & 0xC0) == 0x80; en--) {
                    }
                rc = jqm_in_arena_put(ctx, r, &total_bytes, es, en, &err_offs[i], fn);
                JS_FreeCString(ctx, es);
                if (rc) {
                    JS_FreeValue(ctx, ev);
                    goto fail;
                }
                jqm_scrub(r->in_arena + (err_offs[i] - 1), en);
                it->data_len = en;
            }
            JS_FreeValue(ctx, ev);
        }
        for (i = 0; i < len; i++)
            r->items[i].data = err_offs[i] ? r->in_arena + (err_offs[i] - 1) : NULL;
    }
    if (err_offs != stack_offs)
        free(err_offs);
    r->op.items = r->items;
    r->op.nitems = len;
    return jqm_run(ctx, this_val, r);
fail:
    if (err_offs != stack_offs)
        free(err_offs);
    jqm_req_free(JS_GetRuntime(ctx), r);
    return JS_EXCEPTION;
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
    int rc;
    if (jqm_opts_bag(ctx, argc, argv, 3, keys, countof(keys), fn))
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
    rc = jq_repeat_check(r->expr, r->op.expr_len, r->tz, r->op.tz_len, why, sizeof why);
    if (rc < 0) {
        if (rc == -2)
            JS_ThrowOutOfMemory(ctx);
        else
            JS_ThrowRangeError(ctx, "%s: %s", fn, why);
        goto fail;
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
        if (jqm_opts_bag(ctx, argc, argv, 3, keys, countof(keys), fn) || jqm_opt_flag(ctx, opts, "retry", fn, &again)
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

static JSValue jqm_dead_or_retry_dead(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const keys[] = { "limit", "after" };
    static const char* const fns[] = { "JobQueue.dead", "JobQueue.retryDead" };
    const char* fn = fns[magic];
    JSValueConst opts = argc > 0 ? argv[0] : JS_UNDEFINED;
    jqm_req_t* r;
    if (jqm_opts_bag(ctx, argc, argv, 0, keys, countof(keys), fn))
        return JS_EXCEPTION;
    r = jqm_req_new(ctx, magic ? JQ_RETRY_DEAD : JQ_DEAD);
    if (!r)
        return JS_EXCEPTION;
    r->op.limit = 100;
    if (jqm_opt_int(ctx, opts, "limit", fn, 1, magic ? (int64_t)JQ_MANY_MAX : 1000, &r->op.limit)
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
    if (jqm_opts_bag(ctx, argc, argv, 0, keys, countof(keys), fn))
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

enum { JQM_NOARG_COUNTS, JQM_NOARG_LIST_REPEATS, JQM_NOARG_VERIFY };

static JSValue jqm_noarg(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const jq_kind_t kinds[] = { JQ_COUNTS, JQ_LIST_REPEATS, JQ_VERIFY };
    jqm_req_t* r = jqm_req_new(ctx, kinds[magic]);
    (void)argc;
    (void)argv;
    return r ? jqm_run(ctx, this_val, r) : JS_EXCEPTION;
}

static JSValue jqm_checkpoint(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char fn[] = "JobQueue.checkpoint";
    jqm_req_t* r = jqm_req_new(ctx, JQ_CHECKPOINT);
    if (!r)
        return JS_EXCEPTION;
    r->op.ckpt_mode = JQ_CKPT_PASSIVE;
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        size_t n = 0;
        const char* s = dyn_arg_cstrlen(ctx, argv[0], fn, "mode", &n);
        if (!s) {
            jqm_req_free(JS_GetRuntime(ctx), r);
            return JS_EXCEPTION;
        }
        if (n == 7 && !memcmp(s, "passive", 7))
            r->op.ckpt_mode = JQ_CKPT_PASSIVE;
        else if (n == 4 && !memcmp(s, "full", 4))
            r->op.ckpt_mode = JQ_CKPT_FULL;
        else if (n == 7 && !memcmp(s, "restart", 7))
            r->op.ckpt_mode = JQ_CKPT_RESTART;
        else if (n == 8 && !memcmp(s, "truncate", 8))
            r->op.ckpt_mode = JQ_CKPT_TRUNCATE;
        else {
            JS_FreeCString(ctx, s);
            jqm_req_free(JS_GetRuntime(ctx), r);
            return JS_ThrowRangeError(ctx, "%s: mode must be \"passive\", \"full\", \"restart\" or \"truncate\"", fn);
        }
        JS_FreeCString(ctx, s);
    }
    return jqm_run(ctx, this_val, r);
}

static JSValue jqm_resolved(JSContext* ctx)
{
    JSValue funcs[2], promise, ret, v = JS_UNDEFINED;
    promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise))
        return promise;
    ret = JS_Call(ctx, funcs[0], JS_UNDEFINED, 1, (JSValueConst*)&v);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    if (JS_IsException(ret)) {
        JS_FreeValue(ctx, promise);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, ret);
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
    if (JS_IsException(p)) {
        q->closing = was;
        return JS_EXCEPTION;
    }
    jqw_stop_all(ctx, q);
    if (JS_HasUncatchableException(ctx)) {
        JS_FreeValue(ctx, p);
        return JS_EXCEPTION;
    }
    return p;
}

// Dispose callback: queued operations still run, the database closes after the last one.
static void jqm_dispose(void* native)
{
    jqm_q_t* q = native;
    q->orphan = q->closing = 1;
    jqm_idle_destroy(q);
}

static JSValue jqm_dispose_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    jqm_q_t* q;
    (void)argc;
    (void)argv;
    if (!JS_GetOpaque2(ctx, this_val, jqm_class_id))
        return JS_EXCEPTION;
    q = dyn_res_peek(this_val, jqm_class_id);
    if (q) {
        dyn_res_mark_closed(JS_GetRuntime(ctx), this_val, jqm_class_id);
        q->closing = 1;
        jqw_stop_all(ctx, q);
        jqm_dispose(q);
    }
    return JS_HasUncatchableException(ctx) ? JS_EXCEPTION : JS_UNDEFINED;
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
        "busyTimeoutMs", "durable", "strictLease" };
    static const char fn[] = "JobQueue";
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED, pathv = argc > 0 ? argv[0] : JS_UNDEFINED;
    int64_t max_attempts = 5, backoff_ms = 1000, backoff_max_ms = 3600000, lease_ms = 30000, busy_ms = 5000;
    double jitter = 0.5;
    int durable = 0, strict_lease = 0;
    char *path = NULL, *queue = NULL;
    jqm_q_t* q;
    JSValue v;

    if (jqm_opts_bag(ctx, argc, argv, 1, keys, countof(keys), fn))
        return JS_EXCEPTION;
    if (jqm_opt_int(ctx, opts, "maxAttempts", fn, 1, 1000, &max_attempts)
        || jqm_opt_int(ctx, opts, "backoffMs", fn, 0, JQM_MAX_LEASE, &backoff_ms)
        || jqm_opt_int(ctx, opts, "backoffMaxMs", fn, 0, JQM_MAX_DELAY, &backoff_max_ms)
        || jqm_opt_int(ctx, opts, "leaseMs", fn, 1, JQM_MAX_LEASE, &lease_ms)
        || jqm_opt_int(ctx, opts, "busyTimeoutMs", fn, 0, 60000, &busy_ms)
        || jqm_opt_flag(ctx, opts, "durable", fn, &durable)
        || jqm_opt_flag(ctx, opts, "strictLease", fn, &strict_lease))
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
        // Borrowed: the bytes live in the Path object.
        const char* s = dyn_path_borrow(ctx, pathv, "path", &n);
        if (s) {
            if (!n || n > 4096 || memchr(s, 0, n))
                JS_ThrowRangeError(ctx, "%s: path must be 1..4096 bytes without NUL", fn);
            else
                path = jqm_copy(ctx, s, n);
        }
    } else if (jqm_name(ctx, pathv, fn, "path", 4096, &path, NULL)) {
        path = NULL;
    }
    if (!path)
        goto fail;
    q = calloc(1, sizeof(*q));
    if (q)
        q->store = jq_new_ex(path, queue ? queue : "default", (int)busy_ms, durable, strict_lease);
    if (!q || !q->store) {
        free(q);
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    free(path);
    free(queue);
    q->rt = JS_GetRuntime(ctx);
    q->is_memory = jq_is_memory(q->store);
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
    JS_CFUNC_DEF("addMany", 1, jqm_add_many),
    JS_CFUNC_DEF("lease", 0, jqm_lease),
    JS_CFUNC_MAGIC_DEF("complete", 2, jqm_on_job, JQM_COMPLETE),
    JS_CFUNC_MAGIC_DEF("completeMany", 1, jqm_leases_many, JQM_MANY_COMPLETE),
    JS_CFUNC_MAGIC_DEF("extend", 2, jqm_on_job, JQM_EXTEND),
    JS_CFUNC_MAGIC_DEF("extendMany", 1, jqm_leases_many, JQM_MANY_EXTEND),
    JS_CFUNC_MAGIC_DEF("fail", 2, jqm_on_job, JQM_FAIL),
    JS_CFUNC_MAGIC_DEF("failMany", 1, jqm_leases_many, JQM_MANY_FAIL),
    JS_CFUNC_MAGIC_DEF("retry", 1, jqm_on_job, JQM_RETRY),
    JS_CFUNC_MAGIC_DEF("retryMany", 1, jqm_ids_many, JQM_MANY_RETRY),
    JS_CFUNC_MAGIC_DEF("retryDead", 0, jqm_dead_or_retry_dead, 1),
    JS_CFUNC_MAGIC_DEF("dead", 0, jqm_dead_or_retry_dead, 0),
    JS_CFUNC_DEF("purge", 0, jqm_purge),
    JS_CFUNC_MAGIC_DEF("counts", 0, jqm_noarg, JQM_NOARG_COUNTS),
    JS_CFUNC_MAGIC_DEF("get", 1, jqm_by_id, 0),
    JS_CFUNC_MAGIC_DEF("getMany", 1, jqm_ids_many, JQM_MANY_GET),
    JS_CFUNC_MAGIC_DEF("remove", 1, jqm_by_id, 1),
    JS_CFUNC_MAGIC_DEF("removeMany", 1, jqm_ids_many, JQM_MANY_REMOVE),
    JS_CFUNC_DEF("repeat", 3, jqm_repeat),
    JS_CFUNC_DEF("unrepeat", 1, jqm_unrepeat),
    JS_CFUNC_MAGIC_DEF("listRepeats", 0, jqm_noarg, JQM_NOARG_LIST_REPEATS),
    JS_CFUNC_MAGIC_DEF("verify", 0, jqm_noarg, JQM_NOARG_VERIFY),
    JS_CFUNC_DEF("checkpoint", 0, jqm_checkpoint),
    JS_CFUNC_DEF("process", 1, jqw_process),
    JS_CFUNC_DEF("close", 0, jqm_close),
    JS_CFUNC_DEF("dispose", 0, jqm_dispose_method),
    JS_CFUNC_DEF("[Symbol.dispose]", 0, jqm_dispose_method),
    JS_CFUNC_DEF("[Symbol.asyncDispose]", 0, jqm_close),
    JS_CGETSET_DEF("closed", jqm_closed, NULL),
};

static int jqm_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_class_ensure(ctx, &jqm_flush_class_id, &jqm_flush_class) < 0
        || JS_SetClassReaction(JS_GetRuntime(ctx), jqm_flush_class_id, jqm_flush_react) < 0)
        return -1;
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

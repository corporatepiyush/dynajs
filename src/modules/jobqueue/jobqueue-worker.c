#include "jobqueue-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_JOBQUEUE) && defined(CONFIG_SQLITE)

#include "core/dyn-tokbucket.h"
#include "core/dyn-timer.h"
#include "dyna-class.h"
#include "modules/libc/libc-internal.h"

#define JQW_MAX_CONCURRENCY 1000
#define JQW_MAX_POLL 3600000LL
#define JQW_MAX_RATE 1000000000LL

enum { JQW_CALL, JQW_SETTLE, JQW_REPORT };

typedef struct {
    int64_t id, token;
    uint8_t used, lost;
} jqw_slot_t;

typedef struct jqw {
    struct jqw* next;
    // NULL once the worker is done.
    jqm_q_t* q;
    // self is not counted: the timer, every pending request and every run of the worker hold the object.
    JSValue self;
    // Owned and marked; queue keeps q alive, tick is the timer callback created once.
    JSValue queue, fn, on_error, stop_p, tick;
    // One slot per concurrent handler and O(1) freelist; freed by the finalizer.
    jqw_slot_t* slots;
    uint32_t* free_slots;
    uint32_t concurrency, free_top, running, acks;
    int64_t lease_ms, poll_ms, burst, tokens;
    uint32_t rate;
    uint64_t refilled, poll_at, beat_at, timer_at;
    int32_t timer;
    uint8_t leasing, kick, want_lease, stopping, pumping, repump, done, marked;
} jqw_t;

// A lease run or an error report; held by the reaction queue or the handler promise until it has run.
typedef struct {
    JSValue worker, value;
    uint32_t slot;
    int64_t id, token;
    uint8_t state;
} jqw_run_t;

static JSClassID jqw_class_id, jqw_run_class_id;

static void jqw_pump(JSContext* ctx, jqw_t* w);

static int jqw_swallow(JSContext* ctx)
{
    if (JS_HasUncatchableException(ctx))
        return -1;
    JS_FreeValue(ctx, JS_GetException(ctx));
    return 0;
}

static void jqw_unlink(jqw_t* w)
{
    jqw_t** pp;
    for (pp = &w->q->workers; *pp; pp = &(*pp)->next)
        if (*pp == w) {
            *pp = w->next;
            break;
        }
}

static void jqw_finalizer(JSRuntime* rt, JSValue val)
{
    jqw_t* w = JS_GetOpaque(val, jqw_class_id);
    jqm_q_t* q;
    if (!w)
        return;
    q = w->q;
    if (q) {
        jqw_unlink(w);
        w->q = NULL;
        jqm_idle_destroy(q);
    }
    JS_FreeValueRT(rt, w->queue);
    JS_FreeValueRT(rt, w->fn);
    JS_FreeValueRT(rt, w->on_error);
    JS_FreeValueRT(rt, w->stop_p);
    JS_FreeValueRT(rt, w->tick);
    js_free_rt(rt, w->slots);
    js_free_rt(rt, w->free_slots);
    js_free_rt(rt, w);
}

static void jqw_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark)
{
    jqw_t* w = JS_GetOpaque(val, jqw_class_id);
    if (!w)
        return;
    JS_MarkValue(rt, w->queue, mark);
    JS_MarkValue(rt, w->fn, mark);
    JS_MarkValue(rt, w->on_error, mark);
    JS_MarkValue(rt, w->stop_p, mark);
    JS_MarkValue(rt, w->tick, mark);
}

static void jqw_run_finalizer(JSRuntime* rt, JSValue val)
{
    jqw_run_t* r = JS_GetOpaque(val, jqw_run_class_id);
    if (!r)
        return;
    JS_FreeValueRT(rt, r->worker);
    JS_FreeValueRT(rt, r->value);
    js_free_rt(rt, r);
}

static void jqw_run_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark)
{
    jqw_run_t* r = JS_GetOpaque(val, jqw_run_class_id);
    if (!r)
        return;
    JS_MarkValue(rt, r->worker, mark);
    JS_MarkValue(rt, r->value, mark);
}

static const JSClassDef jqw_class = { "JobWorker", .finalizer = jqw_finalizer, .gc_mark = jqw_mark };
static const JSClassDef jqw_run_class = { "JobRun", .finalizer = jqw_run_finalizer, .gc_mark = jqw_run_mark };

// Takes value; queues the reaction that runs the handler or onError.
static int jqw_run_queue(JSContext* ctx, jqw_t* w, int state, JSValue value, uint32_t slot, int64_t id, int64_t token)
{
    JSValue obj = JS_NewObjectProtoClass(ctx, JS_NULL, jqw_run_class_id);
    jqw_run_t* r = NULL;
    int rc = -1;
    if (!JS_IsException(obj))
        r = js_mallocz(ctx, sizeof *r);
    if (r) {
        r->worker = JS_DupValue(ctx, w->self);
        r->value = value;
        r->slot = slot;
        r->id = id;
        r->token = token;
        r->state = (uint8_t)state;
        JS_SetOpaque(obj, r);
        rc = JS_EnqueueReaction(ctx, obj, JS_UNDEFINED, 0);
    } else {
        JS_FreeValue(ctx, value);
    }
    JS_FreeValue(ctx, obj);
    return rc;
}

static void jqw_report_value(JSContext* ctx, jqw_t* w, JSValue error)
{
    if (!JS_IsFunction(ctx, w->on_error))
        JS_FreeValue(ctx, error);
    else if (jqw_run_queue(ctx, w, JQW_REPORT, error, 0, 0, 0) < 0)
        (void)jqw_swallow(ctx);
}

static void jqw_report(JSContext* ctx, jqw_t* w, const char* message)
{
    JS_ThrowInternalError(ctx, "JobQueue: %s", message);
    if (!JS_HasUncatchableException(ctx))
        jqw_report_value(ctx, w, JS_GetException(ctx));
}

// Takes r.
static int jqw_submit(JSContext* ctx, jqw_t* w, jqm_req_t* r, int role)
{
    r->ctx = ctx;
    r->role = role;
    r->worker = JS_DupValue(ctx, w->self);
    jqm_fill_policy(w->q, &r->op);
    r->op.lease_ms = w->lease_ms;
    if (!jqm_enqueue(ctx, w->q, r))
        return 0;
    jqm_req_free(JS_GetRuntime(ctx), r);
    return -1;
}

static void jqw_report_pending(JSContext* ctx, jqw_t* w)
{
    if (JS_HasUncatchableException(ctx))
        return;
    jqw_report_value(ctx, w, JS_GetException(ctx));
}

// Complete, fail or release of one lease; a submit that fails leaves the job to its lease expiry.
static int jqw_ack(JSContext* ctx, jqw_t* w, jq_kind_t kind, int64_t id, int64_t token, const char* error, size_t len)
{
    jqm_req_t* r = jqm_req_new(ctx, kind);
    if (!r) {
        (void)jqw_swallow(ctx);
        return -1;
    }
    r->op.id = id;
    r->op.token = token;
    if (error && jqm_error_text(ctx, r, error, len)) {
        jqm_req_free(JS_GetRuntime(ctx), r);
        (void)jqw_swallow(ctx);
        return -1;
    }
    w->acks++;
    if (jqw_submit(ctx, w, r, JQW_ACK)) {
        w->acks--;
        jqw_report_pending(ctx, w);
        return -1;
    }
    return 0;
}

static void jqw_release_batch(JSContext* ctx, jqw_t* w, const jq_row_t* rows, const uint16_t* idx, size_t n)
{
    jqm_req_t* r = jqm_req_new(ctx, JQ_RELEASE_MANY);
    size_t i;
    if (!r) {
        (void)jqw_swallow(ctx);
        return;
    }
    r->items = calloc(n, sizeof(*r->items));
    if (!r->items) {
        jqm_req_free(JS_GetRuntime(ctx), r);
        return;
    }
    for (i = 0; i < n; i++) {
        r->items[i].id = rows[idx[i]].id;
        r->items[i].token = rows[idx[i]].token;
    }
    r->op.items = r->items;
    r->op.nitems = n;
    w->acks++;
    if (jqw_submit(ctx, w, r, JQW_ACK)) {
        w->acks--;
        jqw_report_pending(ctx, w);
    }
}

static void jqw_clear_id(JSContext* ctx, int32_t id)
{
    JSValue v;
    if (!id)
        return;
    v = JS_NewInt32(ctx, id);
    JS_FreeValue(ctx, js_os_clearTimeout(ctx, JS_UNDEFINED, 1, (JSValueConst*)&v));
}

static void jqw_clear_timer(JSContext* ctx, jqw_t* w)
{
    jqw_clear_id(ctx, w->timer);
    w->timer = 0;
}

static int jqw_try_lease(JSContext* ctx, jqw_t* w, uint64_t now);

static void jqw_arm(JSContext* ctx, jqw_t* w)
{
    uint64_t at = UINT64_MAX, now;
    JSValue a[2], ret;
    int32_t id = 0;
    if (!w->stopping && !w->leasing && w->running < w->concurrency)
        at = w->poll_at;
    if (w->running && w->beat_at < at)
        at = w->beat_at;
    if (at == UINT64_MAX) {
        jqw_clear_timer(ctx, w);
        return;
    }
    if (w->timer && w->timer_at <= at)
        return;
    now = dyn_timer_now_ms();
    a[0] = w->tick;
    a[1] = JS_NewInt64(ctx, at > now ? (int64_t)(at - now) : 0);
    ret = js_os_setTimeout(ctx, JS_UNDEFINED, 2, (JSValueConst*)a, 0);
    if (!JS_IsException(ret) && JS_ToInt32(ctx, &id, ret) == 0) {
        jqw_clear_timer(ctx, w);
        w->timer = id;
        w->timer_at = at;
    } else if (jqw_swallow(ctx) == 0 && !w->timer && !w->stopping && !w->leasing && w->running < w->concurrency) {
        JSValue hold = JS_DupValue(ctx, w->self);
        w->pumping = 1;
        if (jqw_try_lease(ctx, w, now))
            (void)jqw_swallow(ctx);
        w->pumping = 0;
        if (w->repump && !w->done)
            jqw_pump(ctx, w);
        JS_FreeValue(ctx, hold);
    }
    JS_FreeValue(ctx, ret);
}

static int jqw_try_lease(JSContext* ctx, jqw_t* w, uint64_t now)
{
    uint32_t limit = w->concurrency - w->running;
    jqm_req_t* r;
    w->kick = 0;
    if (w->rate) {
        if (now > w->refilled) {
            w->tokens = dyn_tb_refill(w->tokens, w->burst, w->rate, w->refilled, now);
            w->refilled = now;
        }
        if (w->tokens < DYN_TB_SCALE) {
            w->poll_at = now + dyn_tb_wait_ms(w->tokens, w->rate, DYN_TB_SCALE);
            return 0;
        }
        if ((int64_t)limit > w->tokens / DYN_TB_SCALE)
            limit = (uint32_t)(w->tokens / DYN_TB_SCALE);
    }
    r = jqm_req_new(ctx, JQ_LEASE);
    if (!r)
        return -1;
    r->op.limit = limit;
    r->op.want_next = 2;
    w->leasing = 1;
    if (jqw_submit(ctx, w, r, JQW_LEASE)) {
        w->leasing = 0;
        return -1;
    }
    return 0;
}

// Stopped with no handler, lease or acknowledgement left: detach, resolve stop() and let the queue go.
static void jqw_done(JSContext* ctx, jqw_t* w)
{
    jqm_q_t* q = w->q;
    JSValue queue = w->queue, fn = w->fn;
    if (!q)
        return;
    w->done = 1;
    jqw_clear_timer(ctx, w);
    jqw_unlink(w);
    w->q = NULL;
    w->queue = w->fn = JS_UNDEFINED;
    JS_FreeValue(ctx, w->tick);
    w->tick = JS_UNDEFINED;
    if (!JS_IsUndefined(w->stop_p) && dyn_settle(ctx, w->stop_p, JS_UNDEFINED, 0) < 0)
        (void)jqw_swallow(ctx);
    // Last use of q: either call may destroy it.
    if (!q->workers && q->closers)
        jqm_flush_closers(ctx, q);
    else
        jqm_idle_destroy(q);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, queue);
}

static void jqw_pump(JSContext* ctx, jqw_t* w)
{
    JSValue keep;
    if (w->done || w->q->dead)
        return;
    if (w->pumping) {
        w->repump = 1;
        return;
    }
    keep = JS_DupValue(ctx, w->self);
    w->pumping = 1;
    do {
        w->repump = 0;
        if (w->stopping) {
            if (!w->running && !w->acks && !w->leasing)
                jqw_done(ctx, w);
        } else if (!w->leasing && w->running < w->concurrency) {
            uint64_t now = dyn_timer_now_ms();
            if ((w->kick || now >= w->poll_at) && jqw_try_lease(ctx, w, now)) {
                w->poll_at = now + (uint64_t)w->poll_ms;
                (void)jqw_swallow(ctx);
            }
        }
    } while (w->repump && !w->done);
    w->pumping = 0;
    if (!w->done)
        jqw_arm(ctx, w);
    JS_FreeValue(ctx, keep);
}

static void jqw_beat(JSContext* ctx, jqw_t* w)
{
    uint32_t i, count = 0, first = 0, k = 0;
    jqm_req_t* r;
    for (i = 0; i < w->concurrency; i++) {
        if (w->slots[i].used && !w->slots[i].lost) {
            if (!count)
                first = i;
            count++;
        }
    }
    if (!count)
        return;
    if (count == 1) {
        r = jqm_req_new(ctx, JQ_EXTEND);
        if (!r) {
            (void)jqw_swallow(ctx);
            return;
        }
        r->op.id = w->slots[first].id;
        r->op.token = w->slots[first].token;
        r->slot = first;
        if (jqw_submit(ctx, w, r, JQW_BEAT))
            (void)jqw_swallow(ctx);
        return;
    }
    r = jqm_req_new(ctx, JQ_EXTEND_MANY);
    if (!r) {
        (void)jqw_swallow(ctx);
        return;
    }
    r->items = calloc(count, sizeof(*r->items));
    r->slots = calloc(count, sizeof(*r->slots));
    if (!r->items || !r->slots) {
        jqm_req_free(JS_GetRuntime(ctx), r);
        return;
    }
    for (i = 0; i < w->concurrency && k < count; i++) {
        if (!w->slots[i].used || w->slots[i].lost)
            continue;
        r->items[k].id = w->slots[i].id;
        r->items[k].token = w->slots[i].token;
        r->items[k].lease_ms = w->lease_ms;
        r->slots[k] = i;
        k++;
    }
    r->op.items = r->items;
    r->op.nitems = k;
    if (jqw_submit(ctx, w, r, JQW_BEAT))
        (void)jqw_swallow(ctx);
}

static JSValue jqw_tick(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    jqw_t* w = JS_GetOpaque(data[0], jqw_class_id);
    uint64_t now;
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    if (!w || w->done)
        return JS_UNDEFINED;
    w->timer = 0;
    if (w->q->dead)
        return JS_UNDEFINED;
    now = dyn_timer_now_ms();
    if (w->running && now >= w->beat_at) {
        w->beat_at = now + (uint64_t)(w->lease_ms / 3 + 1);
        jqw_beat(ctx, w);
    }
    jqw_pump(ctx, w);
    return JS_HasUncatchableException(ctx) ? JS_EXCEPTION : JS_UNDEFINED;
}

static void jqw_free_slot(jqw_t* w, uint32_t slot)
{
    w->slots[slot].used = 0;
    w->free_slots[w->free_top++] = slot;
    w->running--;
}

// Returns 1 if started, 0 if caller should release the lease, -1 on uncatchable interrupt.
static int jqw_start(JSContext* ctx, jqw_t* w, const jq_row_t* row)
{
    JSValue job;
    if (!w->stopping && w->free_top > 0) {
        uint32_t i = w->free_slots[w->free_top - 1];
        job = jqm_job(ctx, row, 0);
        if (!JS_IsException(job)) {
            w->free_top--;
            if (!w->running)
                w->beat_at = dyn_timer_now_ms() + (uint64_t)(w->lease_ms / 3 + 1);
            w->slots[i].id = row->id;
            w->slots[i].token = row->token;
            w->slots[i].used = 1;
            w->slots[i].lost = 0;
            w->running++;
            if (!jqw_run_queue(ctx, w, JQW_CALL, job, i, row->id, row->token))
                return 1;
            jqw_free_slot(w, i);
        }
        if (jqw_swallow(ctx) < 0)
            return -1;
    }
    return 0;
}

static void jqw_leased(JSContext* ctx, jqw_t* w, const jqm_req_t* r)
{
    uint16_t rel_idx[JQW_MAX_CONCURRENCY];
    size_t nrel = 0, i, started = 0;
    uint64_t now = dyn_timer_now_ms();
    int64_t wait = w->poll_ms;
    if (r->status) {
        w->poll_at = now + (uint64_t)wait;
        jqw_report(ctx, w, r->op.err);
        return;
    }
    for (i = 0; i < r->op.nrows && !JS_HasUncatchableException(ctx); i++) {
        int st = jqw_start(ctx, w, &r->op.rows[i]);
        if (st < 0)
            break;
        if (st == 0) {
            if (nrel < JQW_MAX_CONCURRENCY)
                rel_idx[nrel++] = (uint16_t)i;
        } else {
            started++;
        }
    }
    if (w->rate && started > 0)
        w->tokens -= (int64_t)started * DYN_TB_SCALE;
    if (!JS_HasUncatchableException(ctx)) {
        if (nrel == 1)
            (void)jqw_ack(ctx, w, JQ_RELEASE, r->op.rows[rel_idx[0]].id, r->op.rows[rel_idx[0]].token, NULL, 0);
        else if (nrel > 1)
            jqw_release_batch(ctx, w, r->op.rows, rel_idx, nrel);
    }
    if (!nrel && (int64_t)r->op.nrows >= r->op.limit)
        wait = 0;
    else if (r->op.next_in >= 0 && r->op.next_in < wait)
        wait = r->op.next_in ? r->op.next_in : 1;
    w->poll_at = now + (uint64_t)wait;
}

void jqw_result(jqm_req_t* r)
{
    JSContext* ctx = r->ctx;
    jqw_t* w = JS_GetOpaque(r->worker, jqw_class_id);
    if (!w || w->done)
        return;
    switch (r->role) {
    case JQW_LEASE:
        w->leasing = 0;
        jqw_leased(ctx, w, r);
        break;
    case JQW_ACK:
        w->acks--;
        if (r->status)
            jqw_report(ctx, w, r->op.err);
        else if (r->op.kind == JQ_FAIL && r->op.result == JQ_FAIL_RETRY)
            w->kick = 1;
        break;
    default:
        if (r->status) {
            jqw_report(ctx, w, r->op.err);
        } else if (r->op.kind == JQ_EXTEND) {
            if (!r->op.result && w->slots[r->slot].used && w->slots[r->slot].id == r->op.id
                && w->slots[r->slot].token == r->op.token)
                w->slots[r->slot].lost = 1;
        } else if (r->op.kind == JQ_EXTEND_MANY && r->slots && r->op.item_res) {
            size_t i;
            for (i = 0; i < r->op.nitems; i++) {
                uint32_t s = r->slots[i];
                if (!r->op.item_res[i].result && s < w->concurrency && w->slots[s].used
                    && w->slots[s].id == r->items[i].id && w->slots[s].token == r->items[i].token)
                    w->slots[s].lost = 1;
            }
        }
        break;
    }
    jqw_pump(ctx, w);
}

// An interrupt is pending: only the counters move; unstarted leases expire in the database.
void jqw_dropped(jqm_req_t* r)
{
    jqw_t* w = JS_GetOpaque(r->worker, jqw_class_id);
    if (!w || w->done)
        return;
    if (r->role == JQW_LEASE)
        w->leasing = 0;
    else if (r->role == JQW_ACK)
        w->acks--;
}

static int jqw_settled(JSContext* ctx, jqw_t* w, const jqw_run_t* r, int is_reject, JSValueConst reason)
{
    const char* text = NULL;
    size_t n = 0;
    if (w->done)
        return 0;
    if (is_reject) {
        text = JS_ToCStringLen(ctx, &n, reason);
        if (!text && jqw_swallow(ctx) < 0)
            return -1;
    }
    jqw_free_slot(w, r->slot);
    if (!w->q->dead) {
        int failed;
        if (!is_reject)
            failed = jqw_ack(ctx, w, JQ_COMPLETE, r->id, r->token, NULL, 0);
        else
            failed = jqw_ack(ctx, w, JQ_FAIL, r->id, r->token, text ? text : "handler failed", text ? n : 14);
        if (JS_HasUncatchableException(ctx)) {
            if (text)
                JS_FreeCString(ctx, text);
            return -1;
        }
        if (failed || w->stopping)
            jqw_pump(ctx, w);
        else
            w->want_lease = 1;
    }
    if (text)
        JS_FreeCString(ctx, text);
    return JS_HasUncatchableException(ctx) ? -1 : 0;
}

// Runs the handler; its result, thenable or not, comes back to this run as a second reaction.
static int jqw_call(JSContext* ctx, jqw_t* w, jqw_run_t* r, JSValueConst run)
{
    JSValue p, fn, job = r->value, v, e;
    int rc;
    r->value = JS_UNDEFINED;
    r->state = JQW_SETTLE;
    if (w->done || w->q->dead) {
        JS_FreeValue(ctx, job);
        return 0;
    }
    p = w->stopping ? JS_UNDEFINED : JS_NewPromisePending(ctx);
    if (w->stopping || JS_IsException(p) || JS_PromiseReact(ctx, p, run) < 0) {
        rc = w->stopping ? 0 : jqw_swallow(ctx);
        JS_FreeValue(ctx, job);
        if (!JS_IsException(p))
            JS_FreeValue(ctx, p);
        jqw_free_slot(w, r->slot);
        if (!rc)
            (void)jqw_ack(ctx, w, JQ_RELEASE, r->id, r->token, NULL, 0);
        jqw_pump(ctx, w);
        return rc;
    }
    fn = JS_DupValue(ctx, w->fn);
    v = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&job);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, job);
    if (!JS_IsException(v)) {
        rc = JS_PromiseSettle(ctx, p, v, 0);
    } else if (JS_HasUncatchableException(ctx)) {
        rc = -1;
    } else {
        e = JS_GetException(ctx);
        rc = JS_PromiseSettle(ctx, p, e, 1);
        JS_FreeValue(ctx, e);
    }
    JS_FreeValue(ctx, v);
    JS_FreeValue(ctx, p);
    if (!rc)
        return 0;
    if (jqw_swallow(ctx) < 0)
        return -1;
    if (!w->done) {
        jqw_free_slot(w, r->slot);
        jqw_pump(ctx, w);
    }
    return 0;
}

static JSValue jqw_run_react(JSContext* ctx, JSValueConst run, int magic, int is_reject, JSValueConst arg)
{
    jqw_run_t* r = JS_GetOpaque(run, jqw_run_class_id);
    jqw_t* w;
    int rc = 0;
    (void)magic;
    if (!r)
        return JS_UNDEFINED;
    w = JS_GetOpaque(r->worker, jqw_class_id);
    if (!w)
        return JS_UNDEFINED;
    if (r->state == JQW_CALL) {
        rc = jqw_call(ctx, w, r, run);
    } else if (r->state == JQW_SETTLE) {
        rc = jqw_settled(ctx, w, r, is_reject, arg);
    } else if (JS_IsFunction(ctx, w->on_error)) {
        JSValue h = JS_DupValue(ctx, w->on_error);
        JSValue v = JS_Call(ctx, h, JS_UNDEFINED, 1, (JSValueConst*)&r->value);
        if (JS_IsException(v))
            rc = jqw_swallow(ctx);
        JS_FreeValue(ctx, v);
        JS_FreeValue(ctx, h);
    }
    return rc < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

// Pumps every marked worker; a pump can finish any worker, so the list is searched again each time.
static void jqw_pump_marked(JSContext* ctx, jqm_q_t* q)
{
    for (;;) {
        jqw_t* w = q->workers;
        while (w && !w->marked)
            w = w->next;
        if (!w)
            return;
        w->marked = 0;
        jqw_pump(ctx, w);
    }
}

void jqw_kick(JSContext* ctx, jqm_q_t* q)
{
    jqw_t* w;
    for (w = q->workers; w; w = w->next)
        w->kick = w->marked = 1;
    jqw_pump_marked(ctx, q);
}

void jqw_stop_all(JSContext* ctx, jqm_q_t* q)
{
    jqw_t* w;
    for (w = q->workers; w; w = w->next)
        w->stopping = w->marked = 1;
    jqw_pump_marked(ctx, q);
}

void jqw_before_flush(JSContext* ctx, jqm_q_t* q)
{
    jqw_t* w;
    if (!ctx || q->dead || JS_HasUncatchableException(ctx))
        return;
    for (w = q->workers; w; w = w->next) {
        if (!w->want_lease || w->done)
            continue;
        w->want_lease = 0;
        if (!w->stopping && !w->leasing && w->running < w->concurrency) {
            uint64_t now = dyn_timer_now_ms();
            if ((w->kick || now >= w->poll_at) && jqw_try_lease(ctx, w, now)) {
                w->poll_at = now + (uint64_t)w->poll_ms;
                if (jqw_swallow(ctx) < 0)
                    break;
            }
        }
    }
}

static JSValue jqw_stop(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    jqw_t* w = JS_GetOpaque2(ctx, this_val, jqw_class_id);
    JSValue p;
    (void)argc;
    (void)argv;
    if (!w)
        return JS_EXCEPTION;
    if (JS_IsUndefined(w->stop_p)) {
        p = JS_NewPromisePending(ctx);
        if (JS_IsException(p))
            return p;
        w->stop_p = p;
        if (w->done && dyn_settle(ctx, p, JS_UNDEFINED, 0) < 0)
            return JS_EXCEPTION;
    }
    p = JS_DupValue(ctx, w->stop_p);
    w->stopping = 1;
    if (!w->done)
        jqw_pump(ctx, w);
    if (JS_HasUncatchableException(ctx)) {
        JS_FreeValue(ctx, p);
        return JS_EXCEPTION;
    }
    return p;
}

static JSValue jqw_get(JSContext* ctx, JSValueConst this_val, int magic)
{
    jqw_t* w = JS_GetOpaque2(ctx, this_val, jqw_class_id);
    if (!w)
        return JS_EXCEPTION;
    return magic ? JS_NewBool(ctx, w->stopping) : JS_NewUint32(ctx, w->running);
}

static const JSCFunctionListEntry jqw_proto[] = {
    JS_CFUNC_DEF("stop", 0, jqw_stop),
    JS_CGETSET_MAGIC_DEF("active", jqw_get, NULL, 0),
    JS_CGETSET_MAGIC_DEF("stopped", jqw_get, NULL, 1),
};

int jqw_init(JSContext* ctx)
{
    JSValue proto;
    if (dyn_class_ensure(ctx, &jqw_class_id, &jqw_class) < 0 || dyn_class_ensure(ctx, &jqw_run_class_id, &jqw_run_class) < 0
        || JS_SetClassReaction(JS_GetRuntime(ctx), jqw_run_class_id, jqw_run_react) < 0)
        return -1;
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, jqw_proto, countof(jqw_proto)) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, jqw_class_id, proto);
    return 0;
}

static int jqw_opt_rate(JSContext* ctx, JSValueConst opts, uint32_t* rate, int64_t* burst)
{
    static const char* const keys[] = { "tokensPerSec", "burst" };
    static const char fn[] = "JobQueue.process";
    JSValue v;
    int64_t r = 0, b = 0;
    int rc = -1, is_arr;
    if (!JS_IsObject(opts))
        return 0;
    v = JS_GetPropertyStr(ctx, opts, "rate");
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    is_arr = JS_IsArray(ctx, v);
    if (is_arr < 0) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    if (!JS_IsObject(v) || JS_IsFunction(ctx, v) || is_arr) {
        JS_ThrowTypeError(ctx, "%s: rate must be an object", fn);
    } else if (!dyn_opts_strict(ctx, v, keys, countof(keys)) && !jqm_opt_int(ctx, v, "tokensPerSec", fn, 1, JQW_MAX_RATE, &r)
        && !jqm_opt_int(ctx, v, "burst", fn, 1, JQW_MAX_RATE, &b)) {
        if (!r)
            JS_ThrowTypeError(ctx, "%s: rate.tokensPerSec is required", fn);
        else
            rc = 0;
    }
    JS_FreeValue(ctx, v);
    if (!rc) {
        *rate = (uint32_t)r;
        *burst = (b ? b : r) * DYN_TB_SCALE;
    }
    return rc;
}

JSValue jqw_process(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "concurrency", "leaseMs", "pollMs", "rate", "onError" };
    static const char fn[] = "JobQueue.process";
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED, handler = argc > 0 ? argv[0] : JS_UNDEFINED;
    int64_t concurrency = 1, lease_ms = 0, poll_ms = 1000, burst = 0;
    uint32_t rate = 0, u;
    JSValue on_error = JS_UNDEFINED, obj;
    jqm_q_t* q;
    jqw_t* w;

    if (!JS_IsFunction(ctx, handler))
        return JS_ThrowTypeError(ctx, "%s: handler must be a function", fn);
    if (jqm_opts_bag(ctx, argc, argv, 1, keys, countof(keys), fn)
        || jqm_opt_int(ctx, opts, "concurrency", fn, 1, JQW_MAX_CONCURRENCY, &concurrency)
        || jqm_opt_int(ctx, opts, "leaseMs", fn, 1, JQM_MAX_LEASE, &lease_ms)
        || jqm_opt_int(ctx, opts, "pollMs", fn, 1, JQW_MAX_POLL, &poll_ms) || jqw_opt_rate(ctx, opts, &rate, &burst))
        return JS_EXCEPTION;
    if (JS_IsObject(opts)) {
        on_error = JS_GetPropertyStr(ctx, opts, "onError");
        if (JS_IsException(on_error))
            return on_error;
        if (!JS_IsUndefined(on_error) && !JS_IsFunction(ctx, on_error)) {
            JS_FreeValue(ctx, on_error);
            return JS_ThrowTypeError(ctx, "%s: onError must be a function", fn);
        }
    }
    q = jqm_open_queue(ctx, this_val);
    obj = q ? JS_NewObjectClass(ctx, (int)jqw_class_id) : JS_EXCEPTION;
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, on_error);
        return obj;
    }
    w = js_mallocz(ctx, sizeof *w);
    if (w) {
        w->slots = js_mallocz(ctx, (size_t)concurrency * sizeof *w->slots);
        w->free_slots = w->slots ? js_malloc(ctx, (size_t)concurrency * sizeof *w->free_slots) : NULL;
        if (!w->slots || !w->free_slots) {
            js_free(ctx, w->slots);
            js_free(ctx, w->free_slots);
            js_free(ctx, w);
            w = NULL;
        }
    }
    if (!w) {
        JS_FreeValue(ctx, on_error);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    for (u = 0; u < (uint32_t)concurrency; u++)
        w->free_slots[u] = (uint32_t)concurrency - 1 - u;
    w->free_top = (uint32_t)concurrency;
    w->self = obj;
    w->queue = JS_DupValue(ctx, this_val);
    w->fn = JS_DupValue(ctx, handler);
    w->on_error = on_error;
    w->stop_p = JS_UNDEFINED;
    w->tick = JS_UNDEFINED;
    w->concurrency = (uint32_t)concurrency;
    w->lease_ms = lease_ms ? lease_ms : q->lease_ms;
    w->poll_ms = poll_ms;
    w->rate = rate;
    w->burst = w->tokens = burst;
    w->refilled = w->poll_at = dyn_timer_now_ms();
    w->q = q;
    w->next = q->workers;
    q->workers = w;
    JS_SetOpaque(obj, w);
    w->pumping = 1;
    w->tick = JS_NewCFunctionData(ctx, jqw_tick, 0, 0, 1, &w->self);
    if (JS_IsException(w->tick) || jqw_try_lease(ctx, w, w->poll_at)) {
        jqw_unlink(w);
        w->q = NULL;
        w->done = w->stopping = 1;
        if (!JS_IsException(w->tick))
            JS_FreeValue(ctx, w->tick);
        w->tick = JS_UNDEFINED;
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    w->pumping = 0;
    jqw_arm(ctx, w);
    if (JS_HasUncatchableException(ctx)) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

#endif

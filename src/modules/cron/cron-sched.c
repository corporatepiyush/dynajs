#include "cron-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_CRON)

#include <math.h>
#include <stdio.h>

#include "dyna-class.h"
#include "modules/libc/libc-internal.h"

#define CS_TICK_MAX 60000.0
#define CS_BURST_MAX 100000u
#define CS_MS_MAX 8640000000000000.0
#define CS_NAME_MAX 256
#define CS_NONE ((double)NAN)
#define CS_POLICY_KEYS 7

enum { CS_SKIP, CS_QUEUE, CS_PARALLEL };
enum { CS_CATCH_SKIP, CS_CATCH_ONE, CS_CATCH_ALL };
enum { CS_GET_SIZE, CS_GET_RUNNING, CS_GET_STARTED };
enum { CS_ONERROR = CS_POLICY_KEYS, CS_NOW, CS_SIGNAL, CS_CTOR_KEYS };
enum { CS_CRON_FIRST = CS_POLICY_KEYS, CS_ADD_KEYS = CS_POLICY_KEYS + 4 };

static const char* const cs_ctor_keys[CS_CTOR_KEYS] = { "overlap", "catchUp", "misfireGraceMs", "maxCatchUp", "maxQueue",
    "maxParallel", "jitterMs", "onError", "now", "signal" };
static const char* const cs_add_keys[CS_ADD_KEYS] = { "overlap", "catchUp", "misfireGraceMs", "maxCatchUp", "maxQueue",
    "maxParallel", "jitterMs", "timeZone", "extensions", "fields", "dayMatch" };
static const char* const cs_stop_keys[1] = { "abort" };
static const char* const cs_info_fields[] = { "name", "next", "running", "queued", "runs", "errors", "skipped", "missed",
    "lastRun", "lastError" };
static const char* const cs_ctx_fields[] = { "name", "scheduledAt", "startedAt", "signal" };
static const char* const cs_overlap_names[3] = { "skip", "queue", "parallel" };
static const char* const cs_catch_names[3] = { "skip", "one", "all" };

typedef struct {
    double grace, jitter;
    uint32_t max_catch_up, max_queue, max_parallel;
    uint8_t overlap, catch_up;
} CsPolicy;

typedef struct {
    // self is not counted: the job list, the name map and every run of the job hold the object
    JSValue self;
    JSValue name, sched, fn, last_error;
    double due, last_run;
    double* queue;
    uint64_t seq, runs, errors, skipped, missed;
    uint32_t qhead, qlen, qcap, active, slot;
    int32_t hidx;
    CsPolicy p;
    uint8_t removed, reboot, ran;
} CsJob;

typedef struct {
    JSValue now, on_error, signal, on_abort, ctrl, run_signal, map;
    // jobs holds one ref per listed job (UNDEFINED is a tombstone, compacted only while no start() walks the list)
    JSValue* jobs;
    // pending holds one ref per run waiting on a jitter timer; the timer callback or a drop releases it
    JSValue* pending;
    JSValue* waiters;
    // heap entries are weak: a job leaves the heap before the list drops its ref
    CsJob** heap;
    uint32_t njobs, capjobs, live, iter;
    uint32_t nheap, capheap;
    uint32_t npending, cappending;
    uint32_t nwaiters, capwaiters;
    uint64_t seq;
    uint32_t active;
    int32_t timer;
    CsPolicy defaults;
    // the JobInfo and JobContext shapes, owned until the scheduler is finalized
    JSObjectTemplate* info_tpl;
    JSObjectTemplate* ctx_tpl;
    uint8_t started;
} CronSch;

typedef struct {
    // a run holds its scheduler and job until settled; p1's reaction holds the run, a cycle the GC can collect
    JSValue sched, job, signal, outer, p1, arg;
    double at, started_at;
    int32_t timer, pidx;
    uint8_t manual, called;
} CsRun;

static JSClassID cs_class_id, cs_job_class_id, cs_run_class_id;

static int cs_launch(JSContext* ctx, JSValueConst self, CronSch* s, CsJob* j, double at);
static int cs_tick(JSContext* ctx, JSValueConst self, CronSch* s);
static JSValue cs_stop(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);

static int cs_swallow(JSContext* ctx)
{
    if (JS_HasUncatchableException(ctx))
        return -1;
    JS_FreeValue(ctx, JS_GetException(ctx));
    return 0;
}

static JSValue cs_resolved(JSContext* ctx, JSValueConst v, int is_reject)
{
    JSValue p = JS_NewPromisePending(ctx);
    if (!JS_IsException(p) && dyn_settle(ctx, p, v, is_reject) < 0) {
        JS_FreeValue(ctx, p);
        return JS_EXCEPTION;
    }
    return p;
}

static JSValue cs_rejected(JSContext* ctx)
{
    JSValue e, p;
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    e = JS_GetException(ctx);
    p = cs_resolved(ctx, e, 1);
    JS_FreeValue(ctx, e);
    return p;
}

static int cs_type_error(JSContext* ctx, const char* what)
{
    JS_ThrowTypeError(ctx, "dyna:cron Scheduler: %s", what);
    return -1;
}

static void cs_throw_named(JSContext* ctx, const char* what, JSValueConst name)
{
    JSValue q = JS_JSONStringify(ctx, name, JS_UNDEFINED, JS_UNDEFINED);
    const char* t;
    if (JS_IsException(q))
        return;
    t = JS_ToCString(ctx, q);
    JS_FreeValue(ctx, q);
    if (!t)
        return;
    JS_ThrowTypeError(ctx, "dyna:cron Scheduler: %s %s", what, t);
    JS_FreeCString(ctx, t);
}

static int cs_grow(JSContext* ctx, void** buf, uint32_t* cap, uint32_t need, size_t elem)
{
    uint32_t c = *cap ? *cap : 4;
    size_t bytes;
    void* p;
    if (need <= *cap)
        return 0;
    while (c < need && c < (1u << 30))
        c *= 2;
    if (c < need || DYN_CKD_MUL(&bytes, (size_t)c, elem)) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    p = js_realloc(ctx, *buf, bytes);
    if (!p)
        return -1;
    *buf = p;
    *cap = c;
    return 0;
}

static int cs_before(const CsJob* a, const CsJob* b)
{
    return a->due < b->due || (a->due == b->due && a->seq < b->seq);
}

static void cs_heap_set(CronSch* s, uint32_t i, CsJob* j)
{
    s->heap[i] = j;
    j->hidx = (int32_t)i;
}

static void cs_heap_sift(CronSch* s, uint32_t i)
{
    CsJob* j = s->heap[i];
    while (i > 0 && cs_before(j, s->heap[(i - 1) / 2])) {
        cs_heap_set(s, i, s->heap[(i - 1) / 2]);
        i = (i - 1) / 2;
    }
    for (;;) {
        uint32_t c = 2 * i + 1;
        if (c >= s->nheap)
            break;
        if (c + 1 < s->nheap && cs_before(s->heap[c + 1], s->heap[c]))
            c++;
        if (!cs_before(s->heap[c], j))
            break;
        cs_heap_set(s, i, s->heap[c]);
        i = c;
    }
    cs_heap_set(s, i, j);
}

static void cs_heap_remove(CronSch* s, CsJob* j)
{
    uint32_t i;
    CsJob* last;
    if (j->hidx < 0)
        return;
    i = (uint32_t)j->hidx;
    j->hidx = -1;
    last = s->heap[--s->nheap];
    if (i < s->nheap) {
        cs_heap_set(s, i, last);
        cs_heap_sift(s, i);
    }
}

static void cs_set_due(CronSch* s, CsJob* j, double due)
{
    cs_heap_remove(s, j);
    j->due = due;
    if (isnan(due))
        return;
    j->seq = s->seq++;
    cs_heap_set(s, s->nheap++, j);
    cs_heap_sift(s, s->nheap - 1);
}

static void cs_job_finalizer(JSRuntime* rt, JSValue val)
{
    CsJob* j = JS_GetOpaque(val, cs_job_class_id);
    if (!j)
        return;
    JS_FreeValueRT(rt, j->name);
    JS_FreeValueRT(rt, j->sched);
    JS_FreeValueRT(rt, j->fn);
    JS_FreeValueRT(rt, j->last_error);
    js_free_rt(rt, j->queue);
    js_free_rt(rt, j);
}

static void cs_job_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark)
{
    CsJob* j = JS_GetOpaque(val, cs_job_class_id);
    if (!j)
        return;
    JS_MarkValue(rt, j->name, mark);
    JS_MarkValue(rt, j->sched, mark);
    JS_MarkValue(rt, j->fn, mark);
    JS_MarkValue(rt, j->last_error, mark);
}

static void cs_run_finalizer(JSRuntime* rt, JSValue val)
{
    CsRun* r = JS_GetOpaque(val, cs_run_class_id);
    if (!r)
        return;
    JS_FreeValueRT(rt, r->sched);
    JS_FreeValueRT(rt, r->job);
    JS_FreeValueRT(rt, r->signal);
    JS_FreeValueRT(rt, r->outer);
    JS_FreeValueRT(rt, r->p1);
    JS_FreeValueRT(rt, r->arg);
    js_free_rt(rt, r);
}

static void cs_run_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark)
{
    CsRun* r = JS_GetOpaque(val, cs_run_class_id);
    if (!r)
        return;
    JS_MarkValue(rt, r->sched, mark);
    JS_MarkValue(rt, r->job, mark);
    JS_MarkValue(rt, r->signal, mark);
    JS_MarkValue(rt, r->outer, mark);
    JS_MarkValue(rt, r->p1, mark);
    JS_MarkValue(rt, r->arg, mark);
}

static void cs_finalizer(JSRuntime* rt, JSValue val)
{
    CronSch* s = JS_GetOpaque(val, cs_class_id);
    uint32_t i;
    if (!s)
        return;
    for (i = 0; i < s->njobs; i++)
        JS_FreeValueRT(rt, s->jobs[i]);
    for (i = 0; i < s->npending; i++)
        JS_FreeValueRT(rt, s->pending[i]);
    for (i = 0; i < s->nwaiters; i++)
        JS_FreeValueRT(rt, s->waiters[i]);
    JS_FreeValueRT(rt, s->now);
    JS_FreeValueRT(rt, s->on_error);
    JS_FreeValueRT(rt, s->signal);
    JS_FreeValueRT(rt, s->on_abort);
    JS_FreeValueRT(rt, s->ctrl);
    JS_FreeValueRT(rt, s->run_signal);
    JS_FreeValueRT(rt, s->map);
    JS_FreeObjectTemplateRT(rt, s->info_tpl);
    JS_FreeObjectTemplateRT(rt, s->ctx_tpl);
    js_free_rt(rt, s->jobs);
    js_free_rt(rt, s->pending);
    js_free_rt(rt, s->waiters);
    js_free_rt(rt, s->heap);
    js_free_rt(rt, s);
}

static void cs_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark)
{
    CronSch* s = JS_GetOpaque(val, cs_class_id);
    uint32_t i;
    if (!s)
        return;
    for (i = 0; i < s->njobs; i++)
        JS_MarkValue(rt, s->jobs[i], mark);
    for (i = 0; i < s->npending; i++)
        JS_MarkValue(rt, s->pending[i], mark);
    for (i = 0; i < s->nwaiters; i++)
        JS_MarkValue(rt, s->waiters[i], mark);
    JS_MarkValue(rt, s->now, mark);
    JS_MarkValue(rt, s->on_error, mark);
    JS_MarkValue(rt, s->signal, mark);
    JS_MarkValue(rt, s->on_abort, mark);
    JS_MarkValue(rt, s->ctrl, mark);
    JS_MarkValue(rt, s->run_signal, mark);
    JS_MarkValue(rt, s->map, mark);
    JS_MarkObjectTemplate(rt, s->info_tpl, mark);
    JS_MarkObjectTemplate(rt, s->ctx_tpl, mark);
}

static const JSClassDef cs_class = { "Scheduler", .finalizer = cs_finalizer, .gc_mark = cs_mark };
static const JSClassDef cs_job_class = { "SchedulerJob", .finalizer = cs_job_finalizer, .gc_mark = cs_job_mark };
static const JSClassDef cs_run_class = { "SchedulerRun", .finalizer = cs_run_finalizer, .gc_mark = cs_run_mark };

static JSValue cs_global_member(JSContext* ctx, const char* obj, const char* name)
{
    JSValue g = JS_GetGlobalObject(ctx), o = JS_GetPropertyStr(ctx, g, obj), v;
    JS_FreeValue(ctx, g);
    if (!name || JS_IsException(o))
        return o;
    v = JS_GetPropertyStr(ctx, o, name);
    JS_FreeValue(ctx, o);
    return v;
}

static int cs_now(JSContext* ctx, CronSch* s, double* out)
{
    JSValue f = JS_DupValue(ctx, s->now), r = JS_Call(ctx, f, JS_UNDEFINED, 0, NULL);
    double d = CS_NONE;
    JS_FreeValue(ctx, f);
    if (JS_IsException(r))
        return -1;
    if (JS_IsNumber(r) && JS_ToFloat64(ctx, &d, r) < 0)
        d = CS_NONE;
    JS_FreeValue(ctx, r);
    if (!isfinite(d))
        return cs_type_error(ctx, "now() must return a finite number of milliseconds");
    if (fabs(d) > CS_MS_MAX) {
        JS_ThrowRangeError(ctx, "dyna:cron Scheduler: now() is outside +-8.64e15 ms");
        return -1;
    }
    *out = d;
    return 0;
}

static JSValue cs_noop(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_UNDEFINED;
}

static int cs_report_handled(JSContext* ctx, JSValueConst result)
{
    JSValue then, args[2], r;
    if (JS_ToBool(ctx, result) <= 0)
        return 0;
    then = JS_GetPropertyStr(ctx, result, "then");
    if (JS_IsException(then))
        return -1;
    if (!JS_IsFunction(ctx, then)) {
        JS_FreeValue(ctx, then);
        return 0;
    }
    args[0] = JS_UNDEFINED;
    args[1] = JS_NewCFunction(ctx, cs_noop, "", 1);
    r = JS_IsException(args[1]) ? JS_EXCEPTION : JS_Call(ctx, then, result, 2, (JSValueConst*)args);
    JS_FreeValue(ctx, args[1]);
    JS_FreeValue(ctx, then);
    if (JS_IsException(r))
        return -1;
    JS_FreeValue(ctx, r);
    return 0;
}

static int cs_report(JSContext* ctx, CronSch* s, JSValueConst err, JSValueConst name, double at)
{
    JSValue h, info, args[2], r = JS_EXCEPTION;
    int rc = 0;
    if (!JS_IsFunction(ctx, s->on_error))
        return 0;
    info = JS_NewObject(ctx);
    if (JS_IsException(info))
        return cs_swallow(ctx);
    if (JS_DefinePropertyValueStr(ctx, info, "name", JS_IsUndefined(name) ? JS_NewString(ctx, "") : JS_DupValue(ctx, name), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, info, "scheduledAt", JS_NewFloat64(ctx, at), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, info);
        return cs_swallow(ctx);
    }
    h = JS_DupValue(ctx, s->on_error);
    args[0] = JS_DupValue(ctx, err);
    args[1] = info;
    r = JS_Call(ctx, h, JS_UNDEFINED, 2, (JSValueConst*)args);
    if (JS_IsException(r) || cs_report_handled(ctx, r) < 0)
        rc = cs_swallow(ctx);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, info);
    JS_FreeValue(ctx, h);
    return rc;
}

static int cs_report_exc(JSContext* ctx, CronSch* s, JSValueConst name, double at)
{
    JSValue e;
    int rc;
    if (JS_HasUncatchableException(ctx))
        return -1;
    e = JS_GetException(ctx);
    rc = cs_report(ctx, s, e, name, at);
    JS_FreeValue(ctx, e);
    return rc;
}

static int cs_ask(JSContext* ctx, CronSch* s, CsJob* j, const char* method, double arg, int* has, double* out)
{
    JSValue sched = JS_DupValue(ctx, j->sched), m, a, r = JS_EXCEPTION;
    double d = 0;
    *has = 0;
    m = JS_GetPropertyStr(ctx, sched, method);
    if (!JS_IsException(m)) {
        a = JS_NewFloat64(ctx, arg);
        r = JS_Call(ctx, m, sched, 1, (JSValueConst*)&a);
        JS_FreeValue(ctx, a);
        JS_FreeValue(ctx, m);
    }
    JS_FreeValue(ctx, sched);
    if (!JS_IsException(r)) {
        if (JS_IsNull(r))
            return 0;
        if (JS_IsNumber(r) && JS_ToFloat64(ctx, &d, r) == 0 && isfinite(d)) {
            *has = 1;
            *out = d;
            JS_FreeValue(ctx, r);
            return 0;
        }
        JS_FreeValue(ctx, r);
        JS_ThrowTypeError(ctx, "dyna:cron Scheduler: %s() must return a finite number or null", method);
    }
    return cs_report_exc(ctx, s, j->name, 0);
}

static void cs_clear_js_timer(JSContext* ctx, int32_t* id)
{
    JSValue v;
    if (!*id)
        return;
    v = JS_NewInt32(ctx, *id);
    *id = 0;
    JS_FreeValue(ctx, js_os_clearTimeout(ctx, JS_UNDEFINED, 1, (JSValueConst*)&v));
}

static int cs_set_js_timer(JSContext* ctx, JSCFunctionData* fn, JSValueConst data, double ms, int32_t* id)
{
    JSValue f = JS_NewCFunctionData(ctx, fn, 0, 0, 1, &data), a[2], r;
    int rc;
    if (JS_IsException(f))
        return -1;
    a[0] = f;
    a[1] = JS_NewFloat64(ctx, ms);
    r = js_os_setTimeout(ctx, JS_UNDEFINED, 2, (JSValueConst*)a, 0);
    JS_FreeValue(ctx, f);
    if (JS_IsException(r))
        return -1;
    rc = JS_ToInt32(ctx, id, r);
    JS_FreeValue(ctx, r);
    return rc;
}

static JSValue cs_tick_fire(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    CronSch* s = JS_GetOpaque(data[0], cs_class_id);
    JSValue self;
    int rc;
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    if (!s)
        return JS_UNDEFINED;
    self = JS_DupValue(ctx, data[0]);
    s->timer = 0;
    rc = cs_tick(ctx, self, s);
    JS_FreeValue(ctx, self);
    return rc < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

static int cs_arm(JSContext* ctx, JSValueConst self, CronSch* s)
{
    double delay = CS_TICK_MAX, t = 0, due;
    if (!s->started)
        return 0;
    cs_clear_js_timer(ctx, &s->timer);
    if (!s->nheap)
        return 0;
    due = s->heap[0]->due;
    if (cs_now(ctx, s, &t) == 0)
        delay = fmin(fmax(due - t, 0), CS_TICK_MAX);
    else if (cs_report_exc(ctx, s, JS_UNDEFINED, 0) < 0)
        return -1;
    if (!s->started)
        return 0;
    cs_clear_js_timer(ctx, &s->timer);
    return cs_set_js_timer(ctx, cs_tick_fire, self, delay, &s->timer);
}

static void cs_pending_del(JSContext* ctx, CronSch* s, uint32_t i)
{
    JSValue obj = s->pending[i];
    CsRun* r = JS_GetOpaque(obj, cs_run_class_id);
    r->pidx = -1;
    s->pending[i] = s->pending[--s->npending];
    if (i < s->npending)
        ((CsRun*)JS_GetOpaque(s->pending[i], cs_run_class_id))->pidx = (int32_t)i;
    JS_FreeValue(ctx, obj);
}

static void cs_drop_pending(JSContext* ctx, CronSch* s, const CsJob* only)
{
    uint32_t i = s->npending;
    while (i-- > 0) {
        CsRun* r = JS_GetOpaque(s->pending[i], cs_run_class_id);
        CsJob* j = JS_GetOpaque(r->job, cs_job_class_id);
        if (only && j != only)
            continue;
        cs_clear_js_timer(ctx, &r->timer);
        j->active--;
        j->skipped++;
        s->active--;
        cs_pending_del(ctx, s, i);
    }
}

static int cs_wake(JSContext* ctx, CronSch* s)
{
    JSValue* w = s->waiters;
    uint32_t i, n = s->nwaiters;
    int rc = 0;
    if (s->active || !n)
        return 0;
    s->waiters = NULL;
    s->nwaiters = s->capwaiters = 0;
    for (i = 0; i < n; i++) {
        if (dyn_settle(ctx, w[i], JS_UNDEFINED, 0) < 0)
            rc = -1;
        JS_FreeValue(ctx, w[i]);
    }
    js_free(ctx, w);
    return rc;
}

static JSValue cs_run_new(JSContext* ctx, JSValueConst self, CsJob* j, JSValueConst signal, double at)
{
    JSValue obj = JS_NewObjectProtoClass(ctx, JS_NULL, cs_run_class_id);
    CsRun* r;
    if (JS_IsException(obj))
        return obj;
    r = js_mallocz(ctx, sizeof *r);
    if (!r) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    r->sched = JS_DupValue(ctx, self);
    r->job = JS_DupValue(ctx, j->self);
    r->signal = JS_DupValue(ctx, signal);
    r->outer = r->p1 = r->arg = JS_UNDEFINED;
    r->at = at;
    r->pidx = -1;
    JS_SetOpaque(obj, r);
    return obj;
}

static int cs_exec(JSContext* ctx, CronSch* s, JSValueConst run)
{
    CsRun* r = JS_GetOpaque(run, cs_run_class_id);
    CsJob* j = JS_GetOpaque(r->job, cs_job_class_id);
    JSValue o;
    double t = 0;
    r->started_at = r->at;
    if (cs_now(ctx, s, &t) == 0)
        r->started_at = t;
    else if (cs_report_exc(ctx, s, JS_UNDEFINED, 0) < 0)
        return -1;
    o = JS_NewObjectFromTemplate(ctx, s->ctx_tpl);
    if (JS_IsException(o))
        return -1;
    r->arg = o;
    JS_SetTemplateCell(ctx, o, 0, JS_DupValue(ctx, j->name));
    JS_SetTemplateCell(ctx, o, 1, JS_NewFloat64(ctx, r->at));
    JS_SetTemplateCell(ctx, o, 2, JS_NewFloat64(ctx, r->started_at));
    JS_SetTemplateCell(ctx, o, 3, JS_DupValue(ctx, r->signal));
    r->p1 = JS_NewPromisePending(ctx);
    if (JS_IsException(r->p1)) {
        r->p1 = JS_UNDEFINED;
        return -1;
    }
    if (JS_PromiseReact(ctx, r->p1, run) < 0)
        return -1;
    return JS_EnqueueReaction(ctx, run, JS_UNDEFINED, 0);
}

static void cs_uncount(CronSch* s, CsJob* j)
{
    j->active--;
    s->active--;
}

static JSValue cs_jitter_fire(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    CsRun* r = JS_GetOpaque(data[0], cs_run_class_id);
    JSValue run, self;
    CronSch* s;
    int rc = 0;
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    if (!r || r->pidx < 0)
        return JS_UNDEFINED;
    run = JS_DupValue(ctx, data[0]);
    self = JS_DupValue(ctx, r->sched);
    s = JS_GetOpaque(self, cs_class_id);
    r->timer = 0;
    cs_pending_del(ctx, s, (uint32_t)r->pidx);
    if (cs_exec(ctx, s, run) < 0) {
        CsJob* j = JS_GetOpaque(r->job, cs_job_class_id);
        cs_uncount(s, j);
        rc = cs_report_exc(ctx, s, j->name, r->at);
        // a stop() made while the run was starting is still waiting, whatever became of the report
        if (cs_wake(ctx, s) < 0)
            rc = -1;
    }
    JS_FreeValue(ctx, run);
    JS_FreeValue(ctx, self);
    return rc < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

static int cs_jitter_delay(JSContext* ctx, double jitter, double* ms)
{
    JSValue f = cs_global_member(ctx, "Math", "random"), v;
    double d = 0;
    if (JS_IsException(f))
        return -1;
    v = JS_Call(ctx, f, JS_UNDEFINED, 0, NULL);
    JS_FreeValue(ctx, f);
    if (JS_IsException(v))
        return -1;
    if (JS_ToFloat64(ctx, &d, v) < 0) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    *ms = floor(d * (jitter + 1));
    return 0;
}

static int cs_launch_jitter(JSContext* ctx, CronSch* s, CsJob* j, JSValueConst run)
{
    CsRun* r = JS_GetOpaque(run, cs_run_class_id);
    double ms = 0;
    if (cs_jitter_delay(ctx, j->p.jitter, &ms) < 0)
        return -1;
    if (!s->started || j->removed)
        return 1;
    if (cs_grow(ctx, (void**)&s->pending, &s->cappending, s->npending + 1, sizeof *s->pending) < 0
        || cs_set_js_timer(ctx, cs_jitter_fire, run, ms, &r->timer) < 0)
        return -1;
    r->pidx = (int32_t)s->npending;
    s->pending[s->npending++] = JS_DupValue(ctx, run);
    return 0;
}

static int cs_launch(JSContext* ctx, JSValueConst self, CronSch* s, CsJob* j, double at)
{
    JSValue keep = JS_DupValue(ctx, j->self), run;
    int rc = -1;
    j->active++;
    s->active++;
    run = cs_run_new(ctx, self, j, s->run_signal, at);
    if (!JS_IsException(run))
        rc = j->p.jitter > 0 ? cs_launch_jitter(ctx, s, j, run) : cs_exec(ctx, s, run);
    if (rc != 0) {
        cs_uncount(s, j);
        if (rc > 0)
            j->skipped++;
        // a stop() made while the run was starting is still waiting
        if (cs_wake(ctx, s) < 0)
            rc = -1;
        else if (rc > 0)
            rc = 0;
    }
    JS_FreeValue(ctx, run);
    JS_FreeValue(ctx, keep);
    return rc;
}

static uint32_t cs_limit(const CsJob* j)
{
    return j->p.overlap == CS_PARALLEL ? j->p.max_parallel : 1;
}

static int cs_queue_push(JSContext* ctx, CsJob* j, double at)
{
    if (j->qlen == j->qcap) {
        uint32_t cap = j->qcap ? j->qcap * 2 : 4, i;
        double* q = js_malloc(ctx, (size_t)cap * sizeof *q);
        if (!q)
            return -1;
        for (i = 0; i < j->qlen; i++)
            q[i] = j->queue[(j->qhead + i) % j->qcap];
        js_free(ctx, j->queue);
        j->queue = q;
        j->qcap = cap;
        j->qhead = 0;
    }
    j->queue[(j->qhead + j->qlen++) % j->qcap] = at;
    return 0;
}

static void cs_queue_clear(JSContext* ctx, CsJob* j)
{
    js_free(ctx, j->queue);
    j->queue = NULL;
    j->qcap = j->qlen = j->qhead = 0;
}

static int cs_dispatch(JSContext* ctx, JSValueConst self, CronSch* s, CsJob* j, double at)
{
    if (j->active >= cs_limit(j)) {
        if (j->p.overlap == CS_QUEUE && j->qlen < j->p.max_queue)
            return cs_queue_push(ctx, j, at);
        j->skipped++;
        return 0;
    }
    return cs_launch(ctx, self, s, j, at);
}

static int cs_settle_run(JSContext* ctx, CsRun* r, int is_reject, JSValueConst arg)
{
    CronSch* s = JS_GetOpaque(r->sched, cs_class_id);
    CsJob* j = JS_GetOpaque(r->job, cs_job_class_id);
    cs_uncount(s, j);
    j->runs++;
    j->ran = 1;
    j->last_run = r->started_at;
    if (is_reject) {
        j->errors++;
        JS_FreeValue(ctx, j->last_error);
        j->last_error = JS_DupValue(ctx, arg);
        if (!r->manual && cs_report(ctx, s, arg, j->name, r->at) < 0) {
            cs_wake(ctx, s);
            return -1;
        }
    }
    if (j->qlen && j->active < cs_limit(j) && s->started && !j->removed) {
        double at = j->queue[j->qhead];
        j->qhead = (j->qhead + 1) % j->qcap;
        j->qlen--;
        if (cs_launch(ctx, r->sched, s, j, at) < 0) {
            j->skipped++;
            if (cs_report_exc(ctx, s, j->name, at) < 0) {
                cs_wake(ctx, s);
                return -1;
            }
        }
    }
    if (cs_wake(ctx, s) < 0)
        return -1;
    return r->manual ? dyn_settle(ctx, r->outer, arg, is_reject) : 0;
}

static int cs_call_job(JSContext* ctx, CsRun* r)
{
    CsJob* j = JS_GetOpaque(r->job, cs_job_class_id);
    JSValue fn = JS_DupValue(ctx, j->fn), a = r->arg, p = r->p1, v;
    int rc;
    r->arg = r->p1 = JS_UNDEFINED;
    v = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&a);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, a);
    rc = dyn_settle_value(ctx, p, v);
    JS_FreeValue(ctx, v);
    JS_FreeValue(ctx, p);
    if (rc < 0) {
        CronSch* s = JS_GetOpaque(r->sched, cs_class_id);
        // the run's promise is never settled now, so the run ends here and a late reaction is ignored
        r->called = 2;
        cs_uncount(s, j);
        cs_wake(ctx, s);
    }
    return rc;
}

static JSValue cs_run_react(JSContext* ctx, JSValueConst run, int magic, int is_reject, JSValueConst arg)
{
    CsRun* r = JS_GetOpaque(run, cs_run_class_id);
    int rc = 0;
    (void)magic;
    if (!r)
        return JS_UNDEFINED;
    if (!r->called) {
        r->called = 1;
        rc = cs_call_job(ctx, r);
    } else if (r->called == 1) {
        rc = cs_settle_run(ctx, r, is_reject, arg);
    }
    return rc < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

static int cs_schedule(JSContext* ctx, CronSch* s, CsJob* j, double after)
{
    double v = 0;
    int has;
    if (cs_ask(ctx, s, j, "next", after, &has, &v) < 0)
        return -1;
    if (s->started && !j->removed)
        cs_set_due(s, j, has && v > after ? v : CS_NONE);
    return 0;
}

typedef struct {
    double* ring;
    uint64_t total;
    uint32_t cap, keep;
    double small[8];
} CsFires;

static int cs_fires_push(JSContext* ctx, CsFires* f, double at)
{
    if (f->total < f->keep && f->total >= f->cap) {
        uint32_t cap = f->cap * 2 < f->keep ? f->cap * 2 : f->keep;
        double* p = js_malloc(ctx, (size_t)cap * sizeof *p);
        if (!p)
            return -1;
        memcpy(p, f->ring, (size_t)f->total * sizeof *p);
        if (f->ring != f->small)
            js_free(ctx, f->ring);
        f->ring = p;
        f->cap = cap;
    }
    f->ring[f->total < f->keep ? f->total : f->total % f->keep] = at;
    f->total++;
    return 0;
}

static int cs_fires_tail(JSContext* ctx, CronSch* s, CsJob* j, CsFires* f, double now, double last)
{
    double* tail = js_malloc(ctx, (size_t)f->keep * sizeof *tail);
    double from = floor(now) + 1, at = 0;
    uint32_t n = 0;
    int has, rc = 0;
    if (!tail)
        return -1;
    for (;;) {
        if (cs_ask(ctx, s, j, "prev", from, &has, &at) < 0) {
            rc = -1;
            break;
        }
        if (!has || !(at > last) || n >= f->keep)
            break;
        tail[n++] = at;
        from = at;
        if ((n & 1023) == 0 && JS_CheckInterrupt(ctx)) {
            rc = -1;
            break;
        }
    }
    while (rc == 0 && n > 0)
        rc = cs_fires_push(ctx, f, tail[--n]);
    js_free(ctx, tail);
    return rc;
}

static int cs_fires_collect(JSContext* ctx, CronSch* s, CsJob* j, CsFires* f, double due, double now, int* has, double* next)
{
    double last = due;
    if (cs_fires_push(ctx, f, due) < 0)
        return -1;
    for (;;) {
        if (cs_ask(ctx, s, j, "next", last, has, next) < 0)
            return -1;
        if (*has && !(*next > last))
            *has = 0;
        if (!*has || *next > now)
            return 0;
        last = *next;
        if (cs_fires_push(ctx, f, last) < 0)
            return -1;
        if (f->total >= CS_BURST_MAX)
            break;
        if ((f->total & 1023) == 0 && JS_CheckInterrupt(ctx))
            return -1;
    }
    if (cs_fires_tail(ctx, s, j, f, now, last) < 0 || cs_ask(ctx, s, j, "next", now, has, next) < 0)
        return -1;
    if (*has && !(*next > now))
        *has = 0;
    return 0;
}

static int cs_fire(JSContext* ctx, JSValueConst self, CronSch* s, CsJob* j, double due, double now)
{
    CsFires f;
    double next = 0;
    uint32_t n, start, i;
    int has = 0, rc;
    f.ring = f.small;
    f.total = 0;
    f.keep = j->p.catch_up == CS_CATCH_ALL && j->p.max_catch_up > 1 ? j->p.max_catch_up : 1;
    f.cap = f.keep < countof(f.small) ? f.keep : (uint32_t)countof(f.small);
    rc = cs_fires_collect(ctx, s, j, &f, due, now, &has, &next);
    if (rc < 0 || !s->started || j->removed)
        goto done;
    cs_set_due(s, j, has ? next : CS_NONE);
    n = f.total < f.keep ? (uint32_t)f.total : f.keep;
    start = f.total > f.keep ? (uint32_t)(f.total % f.keep) : 0;
    if (j->p.catch_up == CS_CATCH_SKIP && !(now - f.ring[start] <= j->p.grace))
        n = 0;
    j->missed += f.total - n;
    for (i = 0; i < n; i++) {
        double at = f.ring[(start + i) % f.keep];
        if (!s->started || j->removed)
            break;
        if (cs_dispatch(ctx, self, s, j, at) < 0 && cs_report_exc(ctx, s, j->name, at) < 0) {
            rc = -1;
            break;
        }
    }
done:
    if (f.ring != f.small)
        js_free(ctx, f.ring);
    return rc;
}

static int cs_tick(JSContext* ctx, JSValueConst self, CronSch* s)
{
    double now = 0;
    if (!s->started)
        return 0;
    if (cs_now(ctx, s, &now) < 0) {
        if (cs_report_exc(ctx, s, JS_UNDEFINED, 0) < 0)
            return -1;
        if (!s->nheap || !s->started)
            return 0;
        cs_clear_js_timer(ctx, &s->timer);
        return cs_set_js_timer(ctx, cs_tick_fire, self, CS_TICK_MAX, &s->timer);
    }
    while (s->nheap && s->heap[0]->due <= now) {
        CsJob* j = s->heap[0];
        JSValue keep = JS_DupValue(ctx, j->self);
        double due = j->due;
        int rc;
        cs_heap_remove(s, j);
        rc = cs_fire(ctx, self, s, j, due, now);
        if (rc < 0)
            rc = cs_report_exc(ctx, s, j->name, due);
        JS_FreeValue(ctx, keep);
        if (rc < 0)
            return -1;
    }
    return cs_arm(ctx, self, s);
}

static int cs_ensure_ctrl(JSContext* ctx, CronSch* s)
{
    JSValue ctor, c, sig;
    if (!JS_IsUndefined(s->ctrl))
        return 0;
    ctor = cs_global_member(ctx, "AbortController", NULL);
    if (JS_IsException(ctor))
        return -1;
    c = JS_CallConstructor(ctx, ctor, 0, NULL);
    JS_FreeValue(ctx, ctor);
    if (JS_IsException(c))
        return -1;
    sig = JS_GetPropertyStr(ctx, c, "signal");
    if (JS_IsException(sig)) {
        JS_FreeValue(ctx, c);
        return -1;
    }
    if (JS_IsUndefined(s->ctrl)) {
        s->ctrl = c;
        JS_FreeValue(ctx, s->run_signal);
        s->run_signal = sig;
    } else {
        JS_FreeValue(ctx, c);
        JS_FreeValue(ctx, sig);
    }
    return 0;
}

static CsJob* cs_lookup(JSContext* ctx, CronSch* s, JSValueConst name, int* err)
{
    JSAtom a;
    JSValue v;
    CsJob* j;
    *err = 0;
    if (!JS_IsString(name))
        return NULL;
    a = JS_ValueToAtom(ctx, name);
    if (a == JS_ATOM_NULL) {
        *err = -1;
        return NULL;
    }
    v = JS_GetProperty(ctx, s->map, a);
    JS_FreeAtom(ctx, a);
    if (JS_IsException(v)) {
        *err = -1;
        return NULL;
    }
    j = JS_GetOpaque(v, cs_job_class_id);
    JS_FreeValue(ctx, v);
    return j;
}

static int cs_snapshot(JSContext* ctx, JSValueConst o, const char* const* keys, int n, JSValue* vals)
{
    int i;
    for (i = 0; i < n; i++)
        vals[i] = JS_UNDEFINED;
    if (JS_IsUndefined(o))
        return 0;
    if (dyn_opts_strict(ctx, o, keys, n))
        return -1;
    for (i = 0; i < n; i++) {
        vals[i] = JS_GetPropertyStr(ctx, o, keys[i]);
        if (JS_IsException(vals[i])) {
            vals[i] = JS_UNDEFINED;
            return -1;
        }
    }
    return 0;
}

static void cs_free_values(JSContext* ctx, JSValue* v, int n)
{
    int i;
    for (i = 0; i < n; i++)
        JS_FreeValue(ctx, v[i]);
}

static int cs_is_bag(JSContext* ctx, JSValueConst v)
{
    return JS_IsObject(v) && !JS_IsFunction(ctx, v);
}

static int cs_num(JSContext* ctx, JSValueConst v, const char* name, double lo, double hi, int integer, double* out)
{
    double d = 0;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0 || isnan(d) || (integer && !(isfinite(d) && d == floor(d)))) {
        JS_ThrowTypeError(ctx, "dyna:cron Scheduler: %s must be a number%s", name, integer ? " (integer)" : "");
        return -1;
    }
    if (d < lo || d > hi) {
        JS_ThrowRangeError(ctx, "dyna:cron Scheduler: %s must be in %.0f..%.0f", name, lo, hi);
        return -1;
    }
    *out = d;
    return 0;
}

static int cs_count(JSContext* ctx, JSValueConst v, const char* name, double lo, double hi, uint32_t* out)
{
    double d = *out;
    if (cs_num(ctx, v, name, lo, hi, 1, &d) < 0)
        return -1;
    *out = (uint32_t)d;
    return 0;
}

static int cs_one_of(JSContext* ctx, JSValueConst v, const char* name, const char* const* list, uint8_t* out)
{
    const char* t;
    size_t n;
    int i;
    if (JS_IsUndefined(v))
        return 0;
    if (JS_IsString(v)) {
        t = JS_ToCStringLen(ctx, &n, v);
        if (!t)
            return -1;
        for (i = 0; i < 3; i++)
            if (strlen(list[i]) == n && !memcmp(t, list[i], n))
                break;
        JS_FreeCString(ctx, t);
        if (i < 3) {
            *out = (uint8_t)i;
            return 0;
        }
    }
    JS_ThrowTypeError(ctx, "dyna:cron Scheduler: %s must be one of %s, %s, %s", name, list[0], list[1], list[2]);
    return -1;
}

static int cs_policy(JSContext* ctx, const JSValue* v, CsPolicy* p)
{
    if (cs_one_of(ctx, v[0], "overlap", cs_overlap_names, &p->overlap) < 0
        || cs_one_of(ctx, v[1], "catchUp", cs_catch_names, &p->catch_up) < 0
        || cs_num(ctx, v[2], "misfireGraceMs", 0, 86400000, 0, &p->grace) < 0
        || cs_count(ctx, v[3], "maxCatchUp", 1, 10000, &p->max_catch_up) < 0
        || cs_count(ctx, v[4], "maxQueue", 0, 10000, &p->max_queue) < 0
        || cs_count(ctx, v[5], "maxParallel", 1, 1000, &p->max_parallel) < 0
        || cs_num(ctx, v[6], "jitterMs", 0, 86400000, 0, &p->jitter) < 0)
        return -1;
    return 0;
}

static int cs_signal_shape(JSContext* ctx, JSValueConst sig)
{
    JSValue v;
    int ok;
    if (JS_IsUndefined(sig))
        return 0;
    if (JS_IsNull(sig))
        return cs_type_error(ctx, "signal must be an AbortSignal");
    v = JS_GetPropertyStr(ctx, sig, "addEventListener");
    if (JS_IsException(v))
        return -1;
    ok = JS_IsFunction(ctx, v);
    JS_FreeValue(ctx, v);
    if (ok) {
        v = JS_GetPropertyStr(ctx, sig, "aborted");
        if (JS_IsException(v))
            return -1;
        ok = JS_IsBool(v);
        JS_FreeValue(ctx, v);
    }
    return ok ? 0 : cs_type_error(ctx, "signal must be an AbortSignal");
}

static int cs_ctor_values(JSContext* ctx, JSValue* v, CsPolicy* p)
{
    if (cs_policy(ctx, v, p) < 0)
        return -1;
    if (JS_IsUndefined(v[CS_NOW]) || JS_IsNull(v[CS_NOW])) {
        JSValue now = cs_global_member(ctx, "Date", "now");
        if (JS_IsException(now))
            return -1;
        v[CS_NOW] = now;
    }
    if (!JS_IsUndefined(v[CS_ONERROR]) && !JS_IsFunction(ctx, v[CS_ONERROR]))
        return cs_type_error(ctx, "onError must be a function");
    if (!JS_IsFunction(ctx, v[CS_NOW]))
        return cs_type_error(ctx, "now must be a function");
    return cs_signal_shape(ctx, v[CS_SIGNAL]);
}

static JSObjectTemplate* cs_template(JSContext* ctx, const char* const* fields, uint32_t n)
{
    JSAtom a[countof(cs_info_fields)];
    JSObjectTemplate* t = NULL;
    uint32_t i, made = 0;
    for (i = 0; i < n; i++) {
        a[i] = JS_NewAtom(ctx, fields[i]);
        if (a[i] == JS_ATOM_NULL)
            break;
        made++;
    }
    if (made == n) {
        t = JS_NewObjectTemplate(ctx, a, n);
        if (!t)
            JS_ThrowOutOfMemory(ctx);
    }
    for (i = 0; i < made; i++)
        JS_FreeAtom(ctx, a[i]);
    return t;
}

static JSValue cs_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    JSValueConst opts = argc > 0 ? argv[0] : JS_UNDEFINED;
    CsPolicy p = { 60000, 0, 100, 100, 16, CS_SKIP, CS_CATCH_SKIP };
    JSValue vals[CS_CTOR_KEYS], proto, obj = JS_EXCEPTION, map;
    CronSch* s;
    proto = dyn_ctor_proto(ctx, new_target, cs_class_id);
    if (JS_IsException(proto))
        return proto;
    if (!JS_IsUndefined(opts) && !cs_is_bag(ctx, opts)) {
        JS_FreeValue(ctx, proto);
        cs_type_error(ctx, "options must be an object");
        return JS_EXCEPTION;
    }
    if (cs_snapshot(ctx, opts, cs_ctor_keys, CS_CTOR_KEYS, vals) == 0 && cs_ctor_values(ctx, vals, &p) == 0)
        obj = JS_NewObjectProtoClass(ctx, proto, cs_class_id);
    JS_FreeValue(ctx, proto);
    if (!JS_IsException(obj)) {
        map = JS_NewObjectProto(ctx, JS_NULL);
        s = JS_IsException(map) ? NULL : js_mallocz(ctx, sizeof *s);
        if (!s) {
            JS_FreeValue(ctx, map);
            JS_FreeValue(ctx, obj);
            obj = JS_EXCEPTION;
        } else {
            s->now = JS_DupValue(ctx, vals[CS_NOW]);
            s->on_error = JS_DupValue(ctx, vals[CS_ONERROR]);
            s->signal = JS_DupValue(ctx, vals[CS_SIGNAL]);
            s->on_abort = s->ctrl = s->run_signal = JS_UNDEFINED;
            s->map = map;
            s->defaults = p;
            JS_SetOpaque(obj, s);
            s->info_tpl = cs_template(ctx, cs_info_fields, (uint32_t)countof(cs_info_fields));
            if (s->info_tpl)
                s->ctx_tpl = cs_template(ctx, cs_ctx_fields, (uint32_t)countof(cs_ctx_fields));
            if (!s->ctx_tpl) {
                JS_FreeValue(ctx, obj);
                obj = JS_EXCEPTION;
            }
        }
    }
    cs_free_values(ctx, vals, CS_CTOR_KEYS);
    return obj;
}

static CronSch* cs_get(JSContext* ctx, JSValueConst v)
{
    return JS_GetOpaque2(ctx, v, cs_class_id);
}

static JSValue cs_get_prop(JSContext* ctx, JSValueConst this_val, int magic)
{
    CronSch* s = cs_get(ctx, this_val);
    if (!s)
        return JS_EXCEPTION;
    if (magic == CS_GET_STARTED)
        return JS_NewBool(ctx, s->started);
    return JS_NewUint32(ctx, magic == CS_GET_SIZE ? s->live : s->active);
}

static void cs_compact(CronSch* s)
{
    uint32_t i, n = 0;
    if (s->iter || s->njobs - s->live <= s->live + 8)
        return;
    for (i = 0; i < s->njobs; i++) {
        CsJob* j = JS_GetOpaque(s->jobs[i], cs_job_class_id);
        if (!j)
            continue;
        j->slot = n;
        s->jobs[n++] = s->jobs[i];
    }
    s->njobs = n;
}

static int cs_add_sched(JSContext* ctx, JSValueConst schedule, const JSValue* vals, JSValue* out, int* reboot)
{
    int from_text = JS_IsString(schedule), i, inherits = 0;
    JSValue proto, cur, sched;
    if (!from_text)
        for (i = CS_CRON_FIRST; i < CS_ADD_KEYS; i++)
            if (!JS_IsUndefined(vals[i]))
                return cs_type_error(ctx, "timeZone, extensions, fields, dayMatch apply only to a string schedule");
    if (from_text) {
        JSValue o = JS_NewObject(ctx);
        if (JS_IsException(o))
            return -1;
        for (i = CS_CRON_FIRST; i < CS_ADD_KEYS; i++)
            if (!JS_IsUndefined(vals[i]) && JS_DefinePropertyValueStr(ctx, o, cs_add_keys[i], JS_DupValue(ctx, vals[i]), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, o);
                return -1;
            }
        sched = cron_schedule_construct(ctx, schedule, o);
        JS_FreeValue(ctx, o);
        if (JS_IsException(sched))
            return -1;
    } else {
        sched = JS_DupValue(ctx, schedule);
    }
    *reboot = cron_schedule_reboot(sched);
    proto = JS_GetClassProto(ctx, cron_schedule_class_id());
    cur = JS_DupValue(ctx, sched);
    while (*reboot >= 0 && !inherits) {
        JSValue next = JS_GetPrototype(ctx, cur);
        JS_FreeValue(ctx, cur);
        cur = next;
        if (!JS_IsObject(cur))
            break;
        inherits = JS_VALUE_GET_PTR(cur) == JS_VALUE_GET_PTR(proto);
    }
    JS_FreeValue(ctx, proto);
    if (JS_IsException(cur)) {
        JS_FreeValue(ctx, sched);
        return -1;
    }
    JS_FreeValue(ctx, cur);
    if (!inherits) {
        JS_FreeValue(ctx, sched);
        return cs_type_error(ctx, "schedule must be a cron expression string or a CronSchedule");
    }
    *out = sched;
    return 0;
}

static JSValue cs_job_new(JSContext* ctx, JSValueConst name, JSValueConst sched, JSValueConst fn, const CsPolicy* p)
{
    JSValue obj = JS_NewObjectProtoClass(ctx, JS_NULL, cs_job_class_id);
    CsJob* j;
    if (JS_IsException(obj))
        return obj;
    j = js_mallocz(ctx, sizeof *j);
    if (!j) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    j->self = obj;
    j->name = JS_DupValue(ctx, name);
    j->sched = JS_DupValue(ctx, sched);
    j->fn = JS_DupValue(ctx, fn);
    j->last_error = JS_NULL;
    j->due = CS_NONE;
    j->hidx = -1;
    j->p = *p;
    JS_SetOpaque(obj, j);
    return obj;
}

static int cs_insert(JSContext* ctx, CronSch* s, JSValueConst job)
{
    CsJob* j = JS_GetOpaque(job, cs_job_class_id);
    int err = 0;
    JSAtom a;
    if (cs_lookup(ctx, s, j->name, &err)) {
        cs_throw_named(ctx, "duplicate job name", j->name);
        return -1;
    }
    if (err || cs_grow(ctx, (void**)&s->jobs, &s->capjobs, s->njobs + 1, sizeof *s->jobs) < 0
        || cs_grow(ctx, (void**)&s->heap, &s->capheap, s->live + 1, sizeof *s->heap) < 0)
        return -1;
    a = JS_ValueToAtom(ctx, j->name);
    if (a == JS_ATOM_NULL)
        return -1;
    err = JS_DefinePropertyValue(ctx, s->map, a, JS_DupValue(ctx, job), JS_PROP_C_W_E);
    JS_FreeAtom(ctx, a);
    if (err < 0)
        return -1;
    j->slot = s->njobs;
    s->jobs[s->njobs++] = JS_DupValue(ctx, job);
    s->live++;
    return 0;
}

static int cs_add_check(JSContext* ctx, CronSch* s, JSValueConst name, JSValueConst fn)
{
    JSValue l;
    int32_t len = 0;
    int err = 0;
    if (JS_IsString(name)) {
        l = JS_GetPropertyStr(ctx, name, "length");
        if (JS_IsException(l) || JS_ToInt32(ctx, &len, l) < 0)
            return -1;
    }
    if (len < 1 || len > CS_NAME_MAX)
        return cs_type_error(ctx, "name must be a non-empty string of at most 256 characters");
    if (cs_lookup(ctx, s, name, &err)) {
        cs_throw_named(ctx, "duplicate job name", name);
        return -1;
    }
    if (err)
        return -1;
    if (!JS_IsFunction(ctx, fn))
        return cs_type_error(ctx, "fn must be a function");
    return 0;
}

static int cs_add_job(JSContext* ctx, JSValueConst self, CronSch* s, JSValueConst job)
{
    CsJob* j = JS_GetOpaque(job, cs_job_class_id);
    double at = 0;
    int was = s->started;
    if (was && cs_now(ctx, s, &at) < 0)
        return -1;
    if (cs_insert(ctx, s, job) < 0)
        return -1;
    if (!was || !s->started)
        return 0;
    if (cs_schedule(ctx, s, j, at) < 0)
        return -1;
    return cs_arm(ctx, self, s);
}

static JSValue cs_add(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    CronSch* s = cs_get(ctx, this_val);
    JSValueConst name, schedule, fn, opts;
    JSValue vals[CS_ADD_KEYS], sched = JS_UNDEFINED, job = JS_UNDEFINED, ret = JS_EXCEPTION;
    CsPolicy p;
    int reboot = 0;
    if (!s)
        return JS_EXCEPTION;
    name = argc > 0 ? argv[0] : JS_UNDEFINED;
    schedule = argc > 1 ? argv[1] : JS_UNDEFINED;
    fn = argc > 2 ? argv[2] : JS_UNDEFINED;
    opts = argc > 3 ? argv[3] : JS_UNDEFINED;
    if (cs_add_check(ctx, s, name, fn) < 0)
        return JS_EXCEPTION;
    if (!JS_IsUndefined(opts) && !cs_is_bag(ctx, opts)) {
        cs_type_error(ctx, "job options must be an object");
        return JS_EXCEPTION;
    }
    p = s->defaults;
    if (cs_snapshot(ctx, opts, cs_add_keys, CS_ADD_KEYS, vals) == 0
        && cs_add_sched(ctx, schedule, vals, &sched, &reboot) == 0 && cs_policy(ctx, vals, &p) == 0) {
        job = cs_job_new(ctx, name, sched, fn, &p);
        if (!JS_IsException(job)) {
            ((CsJob*)JS_GetOpaque(job, cs_job_class_id))->reboot = (uint8_t)reboot;
            if (cs_add_job(ctx, this_val, s, job) == 0)
                ret = JS_DupValue(ctx, this_val);
        }
    }
    cs_free_values(ctx, vals, CS_ADD_KEYS);
    JS_FreeValue(ctx, sched);
    JS_FreeValue(ctx, job);
    return ret;
}

static JSValue cs_remove(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    CronSch* s = cs_get(ctx, this_val);
    CsJob* j;
    JSValue keep;
    JSAtom a;
    int err, rc;
    if (!s)
        return JS_EXCEPTION;
    j = cs_lookup(ctx, s, argc > 0 ? argv[0] : JS_UNDEFINED, &err);
    if (!j)
        return err ? JS_EXCEPTION : JS_FALSE;
    a = JS_ValueToAtom(ctx, j->name);
    if (a == JS_ATOM_NULL)
        return JS_EXCEPTION;
    keep = JS_DupValue(ctx, j->self);
    rc = JS_DeleteProperty(ctx, s->map, a, 0);
    JS_FreeAtom(ctx, a);
    if (rc < 0) {
        JS_FreeValue(ctx, keep);
        return JS_EXCEPTION;
    }
    j->removed = 1;
    cs_queue_clear(ctx, j);
    cs_heap_remove(s, j);
    JS_FreeValue(ctx, s->jobs[j->slot]);
    s->jobs[j->slot] = JS_UNDEFINED;
    s->live--;
    cs_drop_pending(ctx, s, j);
    cs_compact(s);
    rc = cs_wake(ctx, s);
    JS_FreeValue(ctx, keep);
    return rc < 0 ? JS_EXCEPTION : JS_TRUE;
}

static int cs_put(JSContext* ctx, JSValueConst o, const char* name, JSValue v)
{
    return JS_DefinePropertyValueStr(ctx, o, name, v, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static JSValue cs_job_info(JSContext* ctx, CronSch* s, const CsJob* j)
{
    JSValue o = JS_NewObjectFromTemplate(ctx, s->info_tpl);
    if (JS_IsException(o))
        return o;
    JS_SetTemplateCell(ctx, o, 0, JS_DupValue(ctx, j->name));
    JS_SetTemplateCell(ctx, o, 1, isnan(j->due) ? JS_NULL : JS_NewFloat64(ctx, j->due));
    JS_SetTemplateCell(ctx, o, 2, JS_NewUint32(ctx, j->active));
    JS_SetTemplateCell(ctx, o, 3, JS_NewUint32(ctx, j->qlen));
    JS_SetTemplateCell(ctx, o, 4, JS_NewInt64(ctx, (int64_t)j->runs));
    JS_SetTemplateCell(ctx, o, 5, JS_NewInt64(ctx, (int64_t)j->errors));
    JS_SetTemplateCell(ctx, o, 6, JS_NewInt64(ctx, (int64_t)j->skipped));
    JS_SetTemplateCell(ctx, o, 7, JS_NewInt64(ctx, (int64_t)j->missed));
    JS_SetTemplateCell(ctx, o, 8, j->ran ? JS_NewFloat64(ctx, j->last_run) : JS_NULL);
    JS_SetTemplateCell(ctx, o, 9, JS_DupValue(ctx, j->last_error));
    return o;
}

static JSValue cs_jobs(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    CronSch* s = cs_get(ctx, this_val);
    JSValue out;
    uint32_t i, n = 0;
    (void)argc;
    (void)argv;
    if (!s)
        return JS_EXCEPTION;
    out = JS_NewArray(ctx);
    if (JS_IsException(out))
        return out;
    for (i = 0; i < s->njobs; i++) {
        CsJob* j = JS_GetOpaque(s->jobs[i], cs_job_class_id);
        JSValue o;
        if (!j)
            continue;
        o = cs_job_info(ctx, s, j);
        if (JS_IsException(o) || JS_DefinePropertyValueUint32(ctx, out, n++, o, JS_PROP_C_W_E) < 0
            || ((n & 1023) == 0 && JS_CheckInterrupt(ctx))) {
            JS_FreeValue(ctx, out);
            return JS_EXCEPTION;
        }
    }
    return out;
}

static JSValue cs_on_abort(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    JSValue o, r = JS_EXCEPTION;
    JSAtom a;
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    a = JS_NewAtom(ctx, "stop");
    if (a != JS_ATOM_NULL && cs_put(ctx, o, "abort", JS_TRUE) == 0)
        r = JS_Invoke(ctx, data[0], a, 1, (JSValueConst*)&o);
    JS_FreeAtom(ctx, a);
    JS_FreeValue(ctx, o);
    if (JS_IsException(r))
        return r;
    JS_FreeValue(ctx, r);
    return JS_UNDEFINED;
}

static int cs_signal_call(JSContext* ctx, CronSch* s, const char* method, int argc)
{
    JSValue sig = JS_DupValue(ctx, s->signal), m = JS_GetPropertyStr(ctx, sig, method), args[3], r = JS_EXCEPTION;
    args[0] = JS_NewString(ctx, "abort");
    args[1] = JS_DupValue(ctx, s->on_abort);
    args[2] = JS_UNDEFINED;
    if (argc > 2) {
        args[2] = JS_NewObject(ctx);
        if (!JS_IsException(args[2]) && cs_put(ctx, args[2], "once", JS_TRUE) < 0) {
            JS_FreeValue(ctx, args[2]);
            args[2] = JS_EXCEPTION;
        }
    }
    if (!JS_IsException(m) && !JS_IsException(args[0]) && !JS_IsException(args[2]))
        r = JS_Call(ctx, m, sig, argc, (JSValueConst*)args);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    JS_FreeValue(ctx, args[2]);
    JS_FreeValue(ctx, m);
    JS_FreeValue(ctx, sig);
    if (JS_IsException(r))
        return -1;
    JS_FreeValue(ctx, r);
    return 0;
}

static int cs_signal_listen(JSContext* ctx, JSValueConst self, CronSch* s)
{
    JSValue v = JS_GetPropertyStr(ctx, s->signal, "aborted");
    int aborted;
    if (JS_IsException(v))
        return -1;
    aborted = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    if (aborted)
        return cs_type_error(ctx, "signal is already aborted");
    if (JS_IsUndefined(s->on_abort)) {
        v = JS_NewCFunctionData(ctx, cs_on_abort, 0, 0, 1, &self);
        if (JS_IsException(v))
            return -1;
        s->on_abort = v;
    }
    return cs_signal_call(ctx, s, "addEventListener", 3);
}

static int cs_start_jobs(JSContext* ctx, JSValueConst self, CronSch* s, double now, JSValue* first)
{
    uint32_t i;
    int rc = 0;
    s->iter++;
    for (i = 0; i < s->njobs && s->started && rc == 0; i++) {
        CsJob* j = JS_GetOpaque(s->jobs[i], cs_job_class_id);
        JSValue keep;
        int r;
        if (!j)
            continue;
        keep = JS_DupValue(ctx, j->self);
        r = j->reboot ? cs_dispatch(ctx, self, s, j, now) : cs_schedule(ctx, s, j, now);
        if (r == 0 && (i & 1023) == 1023 && JS_CheckInterrupt(ctx))
            r = -1;
        JS_FreeValue(ctx, keep);
        if (r < 0) {
            if (JS_HasUncatchableException(ctx))
                rc = -1;
            else if (JS_IsUndefined(*first))
                *first = JS_GetException(ctx);
            else
                JS_FreeValue(ctx, JS_GetException(ctx));
        }
    }
    s->iter--;
    cs_compact(s);
    return rc;
}

static JSValue cs_start(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    CronSch* s = cs_get(ctx, this_val);
    JSValue first = JS_UNDEFINED;
    double now = 0;
    (void)argc;
    (void)argv;
    if (!s)
        return JS_EXCEPTION;
    if (s->started)
        return JS_DupValue(ctx, this_val);
    if (cs_now(ctx, s, &now) < 0)
        return JS_EXCEPTION;
    if (!JS_IsUndefined(s->signal) && cs_signal_listen(ctx, this_val, s) < 0)
        return JS_EXCEPTION;
    if (s->started)
        return JS_DupValue(ctx, this_val);
    if (cs_ensure_ctrl(ctx, s) < 0)
        return JS_EXCEPTION;
    if (s->started)
        return JS_DupValue(ctx, this_val);
    s->started = 1;
    if (cs_start_jobs(ctx, this_val, s, now, &first) < 0 || cs_arm(ctx, this_val, s) < 0) {
        JS_FreeValue(ctx, first);
        return JS_EXCEPTION;
    }
    if (!JS_IsUndefined(first))
        return JS_Throw(ctx, first);
    return JS_DupValue(ctx, this_val);
}

static int cs_halt(JSContext* ctx, CronSch* s)
{
    uint32_t i;
    if (!s->started)
        return 0;
    s->started = 0;
    cs_clear_js_timer(ctx, &s->timer);
    for (i = 0; i < s->nheap; i++)
        s->heap[i]->hidx = -1;
    s->nheap = 0;
    cs_drop_pending(ctx, s, NULL);
    for (i = 0; i < s->njobs; i++) {
        CsJob* j = JS_GetOpaque(s->jobs[i], cs_job_class_id);
        if (!j)
            continue;
        cs_queue_clear(ctx, j);
        j->due = CS_NONE;
    }
    return JS_IsUndefined(s->signal) ? 0 : cs_signal_call(ctx, s, "removeEventListener", 2);
}

static int cs_stop_arg(JSContext* ctx, JSValueConst opts, int* abort)
{
    JSValue v[1];
    if (JS_IsUndefined(opts))
        return 0;
    if (!cs_is_bag(ctx, opts))
        return cs_type_error(ctx, "stop options must be an object");
    if (cs_snapshot(ctx, opts, cs_stop_keys, 1, v) < 0)
        return -1;
    *abort = JS_ToBool(ctx, v[0]);
    JS_FreeValue(ctx, v[0]);
    return 0;
}

static int cs_abort_runs(JSContext* ctx, CronSch* s)
{
    JSValue ctl = s->ctrl, r;
    JSAtom a;
    if (JS_IsUndefined(ctl))
        return 0;
    s->ctrl = JS_UNDEFINED;
    a = JS_NewAtom(ctx, "abort");
    r = a == JS_ATOM_NULL ? JS_EXCEPTION : JS_Invoke(ctx, ctl, a, 0, NULL);
    JS_FreeAtom(ctx, a);
    JS_FreeValue(ctx, ctl);
    if (JS_IsException(r))
        return -1;
    JS_FreeValue(ctx, r);
    return 0;
}

static JSValue cs_stop(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    CronSch* s = cs_get(ctx, this_val);
    JSValue p;
    int abort = 0;
    if (!s)
        return JS_EXCEPTION;
    if (cs_stop_arg(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &abort) < 0)
        return cs_rejected(ctx);
    if (cs_halt(ctx, s) < 0 || (abort && cs_abort_runs(ctx, s) < 0))
        return JS_EXCEPTION;
    if (!s->active) {
        if (cs_wake(ctx, s) < 0)
            return JS_EXCEPTION;
        return cs_resolved(ctx, JS_UNDEFINED, 0);
    }
    if (cs_grow(ctx, (void**)&s->waiters, &s->capwaiters, s->nwaiters + 1, sizeof *s->waiters) < 0)
        return JS_EXCEPTION;
    p = JS_NewPromisePending(ctx);
    if (!JS_IsException(p))
        s->waiters[s->nwaiters++] = JS_DupValue(ctx, p);
    return p;
}

static JSValue cs_run_manual(JSContext* ctx, JSValueConst self, CronSch* s, CsJob* j, double at)
{
    JSValue run, outer;
    CsRun* r;
    outer = JS_NewPromisePending(ctx);
    if (JS_IsException(outer))
        return outer;
    run = cs_run_new(ctx, self, j, s->run_signal, at);
    if (JS_IsException(run)) {
        JS_FreeValue(ctx, outer);
        return run;
    }
    r = JS_GetOpaque(run, cs_run_class_id);
    r->manual = 1;
    r->outer = JS_DupValue(ctx, outer);
    j->active++;
    s->active++;
    if (cs_exec(ctx, s, run) < 0) {
        cs_uncount(s, j);
        JS_FreeValue(ctx, outer);
        outer = cs_rejected(ctx);
        // wakes even when the rejection is uncatchable: a stop() made while the run was starting is waiting
        if (cs_wake(ctx, s) < 0) {
            JS_FreeValue(ctx, outer);
            outer = JS_EXCEPTION;
        }
    }
    JS_FreeValue(ctx, run);
    return outer;
}

static JSValue cs_run_now(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    CronSch* s = cs_get(ctx, this_val);
    JSValueConst name = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue keep, ret;
    CsJob* j;
    double at = 0;
    int err = 0;
    if (!s)
        return JS_EXCEPTION;
    if (cs_now(ctx, s, &at) < 0)
        return cs_rejected(ctx);
    j = cs_lookup(ctx, s, name, &err);
    if (!j) {
        if (err)
            return JS_EXCEPTION;
        cs_throw_named(ctx, "unknown job", name);
        return cs_rejected(ctx);
    }
    keep = JS_DupValue(ctx, j->self);
    ret = cs_ensure_ctrl(ctx, s) < 0 ? JS_EXCEPTION : cs_run_manual(ctx, this_val, s, j, at);
    JS_FreeValue(ctx, keep);
    return ret;
}

static const JSCFunctionListEntry cs_proto[] = {
    JS_CGETSET_MAGIC_DEF("size", cs_get_prop, NULL, CS_GET_SIZE),
    JS_CGETSET_MAGIC_DEF("running", cs_get_prop, NULL, CS_GET_RUNNING),
    JS_CGETSET_MAGIC_DEF("started", cs_get_prop, NULL, CS_GET_STARTED),
    JS_CFUNC_DEF("add", 4, cs_add),
    JS_CFUNC_DEF("remove", 1, cs_remove),
    JS_CFUNC_DEF("jobs", 0, cs_jobs),
    JS_CFUNC_DEF("start", 0, cs_start),
    JS_CFUNC_DEF("stop", 1, cs_stop),
    JS_CFUNC_DEF("runNow", 1, cs_run_now),
};

int cron_scheduler_register(JSContext* ctx, JSModuleDef* m)
{
    JSValue proto, ctor;
    int rc;
    if (dyn_class_ensure(ctx, &cs_job_class_id, &cs_job_class) < 0 || dyn_class_ensure(ctx, &cs_run_class_id, &cs_run_class) < 0
        || JS_SetClassReaction(JS_GetRuntime(ctx), cs_run_class_id, cs_run_react) < 0)
        return -1;
    if (dyn_register_plain_class(ctx, m, &cs_class_id, &cs_class, cs_proto, (int)countof(cs_proto), cs_ctor, "Scheduler") < 0)
        return -1;
    proto = JS_GetClassProto(ctx, cs_class_id);
    ctor = JS_GetPropertyStr(ctx, proto, "constructor");
    JS_FreeValue(ctx, proto);
    if (JS_IsException(ctor))
        return -1;
    rc = JS_DefinePropertyValueStr(ctx, ctor, "length", JS_NewInt32(ctx, 1), JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, ctor);
    return rc < 0 ? -1 : 0;
}

#endif

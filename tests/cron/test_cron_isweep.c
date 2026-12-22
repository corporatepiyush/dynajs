// covers: c:src/modules/cron/cron-sched.c c:src/modules/cron/cron-module.c -- dyna:cron Scheduler under a one-shot interrupt and failing allocations
// Two sweeps per case (tests/async/test_async_isweep.c is the template):
//  interrupt: tests/lib/dyn-isweep.h fires the interrupt once at poll N for every N; a catch in the Scheduler that keeps the
//             uncatchable exception (clock, next(), onError, job, rejection paths) lets JS run on and the case fails;
//  oom:       tests/lib/dyn-oomrt.h refuses allocation N once (about 200 points per case); no run may crash, leave an
//             exception pending or end with runs still counted (s.running stays 0 after stop()).
// The clock is manual and sits 1 ms before a whole second, so every timer the scheduler arms fires after about 1 ms.
// Usage: test_cron_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#include <limits.h>
#include <signal.h>
#include <unistd.h>

#define CR                                                                                                         \
    "const C = await import('dyna:cron');\n"                                                                       \
    "const nap = () => new Promise((r) => setTimeout(r, 2));\n"                                                    \
    "const until = async (p) => { for (let i = 0; i < 60 && !p(); i++) await nap(); };\n"                          \
    "const halt = async (s, o) => { let done = false; s.stop(o).then(() => { done = true; }, leak); await until(() => done); if (!done) leak('stop never resolved'); };\n" \
    "const drained = async (s) => { for (let i = 0; i < 4; i++) await nap(); if (s.running !== 0) leak('stuck ' + s.running); };\n" \

static const char* const cases[][2] = {
    { "add, jobs, remove, argument errors", CR
        "const s = new C.Scheduler({ overlap: 'queue', maxQueue: 2, now: () => 999, onError: leak });\n"
        "s.add('a', '* * * * * *', () => 1, { timeZone: 'UTC', jitterMs: 0 }); s.add('b', new C.CronSchedule('0 0 * * *'), () => 2);\n"
        "try { s.add('a', '* * * * *', () => 1); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n"
        "try { s.add('c', {}, () => 1); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n"
        "if (s.jobs().length === 2 && s.remove('a') && !s.remove('a') && s.size === 1) ok();\n"
        "await s.runNow('zzz').then(leak, (e) => { if (e instanceof TypeError) ok(); else leak(e); });\n"
        "await halt(s); ok(); await drained(s);\n" },
    { "runNow fulfils and rejects", CR
        "const s = new C.Scheduler({ now: () => 999 });\n"
        "s.add('a', '0 0 1 1 *', () => 7); s.add('b', '0 0 1 1 *', async () => { throw new Error('boom'); });\n"
        "await s.runNow('a').then((v) => { if (v === 7) ok(); }, leak);\n"
        "await s.runNow('b').then(leak, (e) => { if (e.message === 'boom') ok(); else leak(e); });\n"
        "await drained(s);\n" },
    { "tick: catch-up all through the queue", CR
        "let t = 999, n = 0; const s = new C.Scheduler({ now: () => t, catchUp: 'all', overlap: 'queue', onError: leak });\n"
        "s.add('a', '* * * * * *', () => { n++; }); s.add('c', '*/2 * * * * *', () => {}); s.start(); t = 3999;\n"
        "await until(() => n >= 3); if (n >= 3) ok(); await halt(s); await drained(s);\n" },
    { "tick: throwing job, throwing next(), thenable from onError", CR
        "class Bad extends C.CronSchedule { next(f) { if (this.bad) return 'x'; return super.next(f); } }\n"
        "let t = 999, n = 0; const b = new Bad('* * * * * *');\n"
        "const s = new C.Scheduler({ now: () => t, onError: (e) => { if (e.message === 'boom' || e instanceof TypeError) n++; else leak(e); return { then(a, r) { r(1); } }; } });\n"
        "s.add('a', '* * * * * *', () => { throw new Error('boom'); }); s.add('b', b, () => {}); s.start(); b.bad = true; t = 1999;\n"
        "await until(() => n >= 2); if (n >= 2) ok(); await halt(s); await drained(s);\n" },
    { "jitter: pending runs dropped by remove and stop", CR
        "Math.random = () => 0.999; let t = 999; const s = new C.Scheduler({ now: () => t, jitterMs: 60000, onError: leak });\n"
        "s.add('a', '* * * * * *', () => leak('ran')); s.add('b', '* * * * * *', () => leak('ran')); s.start(); t = 1999;\n"
        "await until(() => s.running === 2); if (s.running === 2) ok(); if (s.remove('a') && s.running === 1) ok();\n"
        "await halt(s); await drained(s);\n" },
    { "jitter: a delayed run starts", CR
        "Math.random = () => 0; let t = 999, n = 0; const s = new C.Scheduler({ now: () => t, jitterMs: 5, onError: leak });\n"
        "s.add('a', '* * * * * *', () => { n++; }); s.start(); t = 1999; await until(() => n >= 1); if (n >= 1) ok(); await halt(s); await drained(s);\n" },
    { "stop waits for a run in flight", CR
        "let release; const gate = new Promise((r) => { release = r; }); const s = new C.Scheduler({ now: () => 999 });\n"
        "s.add('a', '0 0 1 1 *', () => gate); const run = s.runNow('a'); let done = false; const stopped = s.stop().then(() => { done = true; });\n"
        "await nap(); if (!done) ok(); release(5); await run.then((v) => { if (v === 5) ok(); }, leak); await stopped; await drained(s);\n" },
    { "AbortSignal and stop({ abort })", CR
        "const ac = new AbortController(); let t = 999, seen = null; const s = new C.Scheduler({ now: () => t, signal: ac.signal, onError: leak });\n"
        "s.add('a', '@reboot', (c) => { seen = c.signal; }); s.start(); await until(() => seen !== null); ac.abort();\n"
        "if (!s.started) ok(); await halt(s, { abort: true }); ok(); await drained(s);\n" },
};

static int oom_fails, oom_runs;

static int oom_once(const char* src, long n, long* used)
{
    JSRuntime* rt = oomrt_new();
    JSContext* ctx;
    JSValue v, g;
    int rc;
    memset(&isw, 0, sizeof(isw));
    js_std_set_worker_new_context_func(isweep_new_ctx);
    js_std_init_handlers(rt);
    ctx = isweep_new_ctx(rt);
    if (!ctx)
        return 3;
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__isweep_leak", JS_NewCFunction(ctx, isweep_leak, "__isweep_leak", 1));
    JS_SetPropertyStr(ctx, g, "__isweep_ok", JS_NewCFunction(ctx, isweep_ok, "__isweep_ok", 0));
    JS_FreeValue(ctx, g);
    JS_SetHostPromiseRejectionTracker(rt, isweep_tracker, NULL);
    oomrt_fail_at = n ? n : LONG_MAX;
    v = JS_Eval(ctx, src, strlen(src), "<oomsweep>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    rc = JS_IsException(v) ? 1 : 0;
    JS_FreeValue(ctx, v);
    if (rc)
        JS_FreeValue(ctx, JS_GetException(ctx));
    else if (js_std_loop(ctx))
        rc = 1;
    else if (JS_HasException(ctx))
        rc = 2;
    if (rc && getenv("OOM_VERBOSE")) {
        JSValue e = JS_GetException(ctx);
        const char* s = JS_ToCString(ctx, e);
        fprintf(stderr, "oom N=%ld rc=%d pending: %s\n", n, rc, s ? s : "?");
        if (s)
            JS_FreeCString(ctx, s);
        else
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_Throw(ctx, e);
    }
    if (used)
        *used = LONG_MAX - oomrt_fail_at;
    oomrt_fail_at = 0;
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
    return rc;
}

static void oom_case(const char* name, const char* body)
{
    const char* only = getenv("ISWEEP_ONLY");
    long points = getenv("OOM_POINTS") ? atol(getenv("OOM_POINTS")) : 200, total = 0, step, n, stale = 0, crash = 0, ran = 0, failed = 0;
    size_t len = strlen(ISWEEP_PRE) + strlen(body) + 1;
    char* src;
    long firstbad = 0;
    int rc;
    if (only && !strstr(name, only))
        return;
    double c0;
    if (isweep_shard_skip())
        return;
    if (isweep_case_cached("o", name, body, 0))
        return;
    c0 = isweep_now_ms();
    src = malloc(len);
    if (!src)
        return;
    snprintf(src, len, "%s%s", ISWEEP_PRE, body);
    if (getenv("OOM_N")) {
        rc = isweep_oom_once(src, atol(getenv("OOM_N")), &total);
        printf("  oom [%s] N=%s rc=%d\n", name, getenv("OOM_N"), rc);
        free(src);
        return;
    }
    if (!getenv("ISWEEP_NOFORK") && isweep_write_src(src) != 0) {
        printf("  FAIL: [oom %s] cannot write %s\n", name, ISWEEP_SRC);
        oom_fails++;
        free(src);
        return;
    }
    rc = isweep_oom_run(src, 0, &total);
    if (rc != 0 || total <= 0) {
        printf("  FAIL: [oom %s] control run rc=%d allocations=%ld\n", name, rc, total);
        oom_fails++;
        free(src);
        isweep_timeline(ISWEEP_PROG, name, "oom fail", isweep_now_ms() - c0);
        return;
    }
    step = points > 0 && total > points ? total / points : 1;
    for (n = 1; n <= total; n += step) {
        rc = isweep_oom_run(src, n, NULL);
        oom_runs++;
        ran++;
        if (rc == 1)
            failed++;
        else if (rc == 2 || rc >= 3) {
            if (!firstbad)
                firstbad = n;
            if (rc == 2)
                stale++;
            else
                crash++;
            if (getenv("OOM_VERBOSE"))
                printf("  bad N=%ld rc=%d\n", n, rc);
            if (getenv("OOM_STOP"))
                break;
        }
    }
    free(src);
    if (stale || crash) {
        oom_fails++;
        printf("  FAIL: [oom %s] %ld runs over %ld allocations: %ld crashed, %ld left an exception pending (first N=%ld)\n", name, ran, total, crash, stale, firstbad);
    } else {
        printf("  ok: [oom %s] %ld runs over %ld allocations (step %ld), %ld failed cleanly\n", name, ran, total, step, failed);
    }
    if (stale || crash)
        isweep_case_done(0, "%ld crashed, %ld left an exception pending", crash, stale);
    else
        isweep_case_done(1, "%ld runs over %ld allocations (step %ld), %ld failed cleanly", ran, total, step, failed);
    isweep_timeline(ISWEEP_PROG, name, stale || crash ? "oom fail" : "oom ok", isweep_now_ms() - c0);
    fflush(stdout);
}

int main(int argc, char** argv)
{
    size_t i;
    long max_n = getenv("ISWEEP_MAX") ? atol(getenv("ISWEEP_MAX")) : 20000;
    int rc;
    rc = isweep_enter(argc, argv);
    if (rc != ISWEEP_PARENT)
        return rc;
    alarm(1200);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        isweep_case(cases[i][0], cases[i][1], max_n);
    if (!getenv("ISWEEP_NO_OOM"))
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
            oom_case(cases[i][0], cases[i][1]);
    isweep_leave_workdir();
    rc = isweep_report("cron_isweep");
    printf("cron_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}

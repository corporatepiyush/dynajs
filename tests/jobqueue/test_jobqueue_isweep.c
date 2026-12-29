// covers: c:src/modules/jobqueue/jobqueue-module.c -- dyna:jobqueue under a one-shot interrupt and failing engine allocations
// The two sweeps of tests/cron/test_jobqueue_isweep.c over queue scripts: no crash, no leak, no pending exception, and no JS after the
// interrupt. SQLite itself is swept by tests/jobqueue/test_jobqk.c. Usage: test_jobqueue_isweep (ISWEEP_ONLY=<substring>).
#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#include <limits.h>
#include <signal.h>
#include <unistd.h>

#define JQ "const M = await import('dyna:jobqueue');\n"
static const char* const cases[][2] = {
    { "every operation once", JQ
        "const q = new M.JobQueue(':memory:', { maxAttempts: 2, backoffMs: 0, jitter: 0 });\n"
        "const a = await q.add('x', { key: 'k', priority: 1 }); await q.add(new Uint8Array([1, 2]));\n"
        "if (a.added && !(await q.add('y', { key: 'k' })).added) ok();\n"
        "const got = await q.lease({ max: 5 }); if (got.length === 2) ok();\n"
        "if (await q.extend(got[0].id, got[0].token)) ok(); if (await q.complete(got[0].id, got[0].token)) ok();\n"
        "if (await q.fail(got[1].id, got[1].token, 'boom') === 'retry') ok();\n"
        "const [again] = await q.lease(); if (await q.fail(again.id, again.token) === 'dead') ok();\n"
        "if ((await q.dead())[0].id === again.id) ok(); if (await q.retry(again.id)) ok(); if (await q.purge() === 0) ok();\n"
        "if ((await q.counts()).waiting === 1) ok(); await q.close(); ok();\n" },
    { "queued calls, close, dispose, dropped queue", JQ
        "const q = new M.JobQueue(':memory:'); const ps = []; for (let i = 0; i < 24; i++) ps.push(q.add('p' + i));\n"
        "const c = q.close(); if ((await Promise.all(ps)).length === 24) ok(); await c; await q.close(); ok();\n"
        "const d = new M.JobQueue(':memory:'); const p = d.add('z'); d.dispose(); d.dispose(); if ((await p).added) ok();\n"
        "if ((await new M.JobQueue(':memory:').add('dropped')).added) ok();\n" },
    { "argument errors and getters", JQ
        "const q = new M.JobQueue(':memory:');\n"
        "try { q.add(1); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n"
        "try { q.add('x', { get key() { throw new Error('mine'); } }); leak('no throw'); } catch (e) { if (e.message === 'mine') ok(); else leak(e); }\n"
        "try { q.fail(1, 1, '\\ud800'.repeat(5000), { retry: 1 }); leak('no throw'); } catch (e) { if (e instanceof TypeError) ok(); else leak(e); }\n"
        "try { new M.JobQueue(':memory:', { queue: '' }); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else leak(e); }\n"
        "if ((await q.add('x', { key: 'k', delayMs: 5 })).added) ok();\n" },
    { "process: success, failure, release at stop, get, remove, repeat", JQ
        "const q = new M.JobQueue(':memory:', { backoffMs: 0, jitter: 0, maxAttempts: 2 });\n"
        "await q.add('a'); await q.add('boom'); await q.add('c', { delayMs: 3 });\n"
        "let n = 0; const sleep = (ms) => new Promise((r) => setTimeout(r, ms));\n"
        "const w = q.process(async (j) => { n++; if (j.payload === 'boom') throw new Error('x'); },\n"
        "  { concurrency: 2, pollMs: 5, leaseMs: 30, rate: { tokensPerSec: 1000, burst: 2 }, onError: () => {} });\n"
        "for (let i = 0; i < 200 && n < 4; i++) await sleep(2);\n"
        "await w.stop(); if (n >= 4) ok();\n"
        "const [d] = await q.dead(); if ((await q.get(d.id)).state === 'dead') ok(); if (await q.remove(d.id)) ok();\n"
        "if ((await q.repeat('r', '@every 100ms', 'p')).next > 0) ok(); if (await q.unrepeat('r')) ok();\n"
        "await q.add('s'); await q.add('t'); const e = q.process(() => {}, { concurrency: 2 }); await e.stop(); ok();\n" },
    { "process: slow handler heartbeats, close from a handler, dispose with a worker", JQ
        "const q = new M.JobQueue(':memory:'); await q.add('slow'); let c;\n"
        "await new Promise((r) => { q.process(async () => { await new Promise((s) => setTimeout(s, 25)); c = q.close(); r(); }, { leaseMs: 12 }); });\n"
        "await c; ok();\n"
        "const d = new M.JobQueue(':memory:'); await d.add('z'); const w = d.process(() => { d.dispose(); });\n"
        "await new Promise((r) => setTimeout(r, 20)); await w.stop(); ok();\n" },
    { "then getter runs during settlement; a database error rejects", JQ
        "Object.defineProperty(Object.prototype, 'then', { configurable: true, get() { return undefined; } });\n"
        "const q = new M.JobQueue('.obj/no-such-dir/q.db');\n"
        "await q.add('x').then(leak, (e) => { if (e.name === 'InternalError' && (!e.message || e.message.includes('open'))) ok(); else leak(e); });\n"
        "const m = new M.JobQueue(':memory:'); await m.add('x'); if ((await m.lease())[0].payload === 'x') ok();\n" },
    { "bulk ops, strictLease, listRepeats, verify, checkpoint", JQ
        "const q = new M.JobQueue(':memory:', { strictLease: true, maxAttempts: 2, backoffMs: 0, jitter: 0 });\n"
        "const a = await q.addMany(['a', { payload: new Uint8Array([3, 4]), key: 'k1', priority: 2 }, { payload: 'dup', key: 'k1' }]);\n"
        "if (a.length === 3 && a[1].added && !a[2].added) ok();\n"
        "const g = await q.getMany([a[0].id, a[1].id, 999]); if (g[0] && g[2] === null) ok();\n"
        "const l = await q.lease({ max: 5, leaseMs: 10000 }); if (l.length === 2) ok();\n"
        "if ((await q.extendMany([{ id: l[0].id, token: l[0].token, leaseMs: 15000 }]))[0]) ok();\n"
        "if ((await q.failMany([{ id: l[0].id, token: l[0].token, error: 'e', retry: false }]))[0] === 'dead') ok();\n"
        "if ((await q.retryDead({ limit: 5 })) === 1) ok();\n"
        "if ((await q.completeMany([{ id: l[1].id, token: l[1].token }]))[0]) ok();\n"
        "if ((await q.removeMany([l[0].id]))[0]) ok();\n"
        "await q.repeat('r1', '@every 1s', 'p'); if ((await q.listRepeats()).length === 1) ok();\n"
        "if ((await q.verify()).ok && !(await q.checkpoint('passive')).busy) ok(); await q.close(); ok();\n" },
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
    rc = isweep_report("jobqueue_isweep");
    printf("jobqueue_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}

// covers: c:src/modules/kv/kv-module.c -- dyna:kv under a one-shot interrupt and failing engine allocations
#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#include <limits.h>
#include <signal.h>
#include <unistd.h>

#define KV_IMP "const M = await import('dyna:kv'); const F = await import('dyna:file');\n"
static const char* const cases[][2] = {
    { "open, crud, batch, delRange, scan, snapshot, compact, persist, verify, stats, close", KV_IMP
        "const d = F.makeTempDir('kvisw-');\n"
        "try {\n"
        "  const kv = await M.KV.open({ path: d, flushBytes: 512, valueThreshold: 64, l0Trigger: 2, background: false });\n"
        "  await kv.put('a', '1'); await kv.put('b', new Uint8Array([2, 3]));\n"
        "  if (await kv.has('a') && (await kv.get('a')).length === 1) ok();\n"
        "  const snap = await kv.snapshot();\n"
        "  await kv.batch([{ type: 'put', key: 'a', value: '9' }, { type: 'del', key: 'b' }, { type: 'put', key: 'c', value: '3' }, { type: 'delRange', start: 'c', end: 'd' }]);\n"
        "  await kv.compact(); await kv.persist({ full: false }); await kv.verify(); await kv.evictCold();\n"
        "  if ((await snap.get('a'))[0] === 49 && (await kv.get('a'))[0] === 57) ok();\n"
        "  if ((await snap.scan({ reverse: true, limit: 2 })).length === 2) ok();\n"
        "  if ((await kv.range({ prefix: 'a', limit: 5 })).length === 1) ok();\n"
        "  if ((await kv.stats()).snapshots === 1) ok();\n"
        "  snap.close(); await kv.close(); await kv.close(); ok();\n"
        "} finally { F.removeAll(d); }\n" },
    { "argument errors, strict options, dispose-in-getter", KV_IMP
        "const d = F.makeTempDir('kvisw-');\n"
        "try {\n"
        "  await M.KV.open({ path: d, bogus: 1 }).then(leak, (e) => { if (e instanceof TypeError) ok(); else leak(e); });\n"
        "  await M.KV.open({ path: d, [Symbol('x')]: 1 }).then(leak, (e) => { if (e instanceof TypeError) ok(); else leak(e); });\n"
        "  const kv = await M.KV.open({ path: d });\n"
        "  await kv.persist({ ['full\\0']: true }).then(leak, (e) => { if (e instanceof TypeError) ok(); else leak(e); });\n"
        "  await kv.batch([{ type: 'bad', key: 'k' }]).then(leak, (e) => { if (e instanceof TypeError) ok(); else leak(e); });\n"
        "  await kv.persist({ get full() { kv.dispose(); return false; } }).then(leak, (e) => { if (e instanceof TypeError) ok(); else leak(e); });\n"
        "  ok();\n"
        "} finally { F.removeAll(d); }\n" },
    { "queued calls, in-memory ctor, close, dispose, dropped store", KV_IMP
        "const d = F.makeTempDir('kvisw-');\n"
        "try {\n"
        "  const mkv = new M.KV(); await mkv.put('m', '1'); await mkv.compact(); await mkv.close();\n"
        "  const kv = await M.KV.open({ path: d }); const ps = [];\n"
        "  for (let i = 0; i < 12; i++) ps.push(kv.put('k' + i, 'v' + i));\n"
        "  await Promise.all(ps); ok();\n"
        "  kv.dispose(); kv.dispose(); ok();\n"
        "} finally { F.removeAll(d); }\n" },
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
    double c0;
    if (only && !strstr(name, only))
        return;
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
    rc = isweep_report("kv_isweep");
    printf("kv_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}

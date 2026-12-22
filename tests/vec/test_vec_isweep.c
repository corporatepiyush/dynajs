// covers: c:src/modules/vec/vec-module.c -- dyna:vec constructor and load under failing allocations and a one-shot interrupt
// Why: dyn_res_wrap already runs the dispose callback when it fails (its fail label), so a caller that disposes again after a
// JS_IsException result frees the native twice. Allocation N is refused once (tests/lib/dyn-oomrt.h); the point where
// dyn_res_wrap's own allocation fails must end cleanly, not abort with "pointer being freed was not allocated".
// The "armed" cases call __oom_arm(k), which refuses the k-th JS allocation from that point (a no-op under the interrupt sweep), so every
// allocation inside the constructor and load is hit, including the two inside dyn_res_wrap.
// Usage: test_vec_isweep (ISWEEP_ONLY=<substring>, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

static void vec_ctx_init(JSContext* ctx);
#define ISWEEP_CTX_INIT vec_ctx_init
#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

static JSValue vec_oom_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int32_t k = 0;
    (void)this_val;
    if (argc > 0 && JS_ToInt32(ctx, &k, argv[0]))
        return JS_EXCEPTION;
    oomrt_fail_at = k;
    return JS_UNDEFINED;
}

static void vec_ctx_init(JSContext* ctx)
{
    JSValue g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__oom_arm", JS_NewCFunction(ctx, vec_oom_arm, "__oom_arm", 1));
    JS_FreeValue(ctx, g);
}

#define VC "const V = await import('dyna:vec');\n"
#define IVF "const x = Float32Array.from({ length: 512 }, (_, i) => (i * 37 % 101) / 101); const ids = Uint32Array.from({ length: 256 }, (_, i) => i); const v = new V.VectorIndex({ dims: 2, index: 'ivfpq', dyna: { nlist: 2 } }); await v.train(x); await v.add(ids, x);\n"

#define BAD "const bad = (m) => { throw new Error(m); };\n"

static const char* const cases[][2] = {
#ifdef ISWEEP_ASAN
    { "armed OOM inside the constructor", VC BAD "let hits = 0; for (let k = 1; k <= 40; k++) { __oom_arm(k); try { new V.VectorIndex({ dims: 4 }); } catch (e) { hits++; } __oom_arm(0); } if (hits > 0) ok(); else bad('armed refusals never reached the constructor');\n" },
    { "armed OOM inside load", VC BAD "const F = await import('dyna:file'); const p = new F.Path('.obj/isweep-vec2.dyv'); new V.VectorIndex({ dims: 2 }).save(p, { fsync: false }); let hits = 0; for (let k = 1; k <= 60; k++) { __oom_arm(k); try { V.VectorIndex.load(p); } catch (e) { hits++; } __oom_arm(0); } if (hits > 0) ok(); else bad('armed refusals never reached load');\n" },
    { "armed OOM inside save", VC BAD "const F = await import('dyna:file'); const v = new V.VectorIndex({ dims: 2 }); const p = new F.Path('.obj/isweep-res.dyv'), gone = new F.Path('.obj/isweep-none/x.dyv'); let hits = 0, errs = 0, wrong = ''; for (let k = 1; k <= 120; k++) { __oom_arm(k); try { const r = v.save(p, { fsync: false }); __oom_arm(0); if (!(r.path && r.bytes > 0 && r.written > 0 && r.incremental === false)) wrong = 'partial save result at ' + k; } catch (e) { __oom_arm(0); hits++; } __oom_arm(k); try { v.save(gone, { fsync: false }); } catch (e) { __oom_arm(0); if (e.name === 'Error') { errs++; if (!e.message || !e.code || !e.errno) wrong = 'partial save error at ' + k; } } __oom_arm(0); } if (wrong) bad(wrong); if (hits > 0 && errs > 0) ok(); else bad('armed refusals never reached save');\n" },
    { "armed OOM inside a queued call", VC BAD "const x = new Float32Array(64 * 4096); const ids = Uint32Array.from({ length: 64 }, (_, i) => i); const row = x.subarray(0, 4096); let hits = 0, queued = 0; for (let k = 1; k <= 60; k++) { const v = new V.VectorIndex({ dims: 4096, index: 'flat' }); const a = v.add(ids, x); let b; __oom_arm(k); try { b = v.add(Uint32Array.of(5000), row); } catch (e) { hits++; } __oom_arm(0); const c = v.search(row, 1); await a; if (b) await b.catch(() => { queued++; }); await c; if ((await v.search(row, 1)).ids.length !== 1) bad('queue broken'); } if (hits > 0 && queued > 0) ok(); else bad('armed refusals never reached a queued call');\n" },
#endif
    { "search options getter", VC "const v = new V.VectorIndex({ dims: 2 }); try { await v.search(new Float32Array(2), 1, { get efSearch() { let s = 0; for (let i = 0; i < 3; i++) s += i; return 10; } }); ok(); } catch (e) { leak(e); }\n" },
    { "saveOffload and loadOffload", VC "const F = await import('dyna:file'); const p = new F.Path('.obj/isweep-off.dyv'); const v = new V.VectorIndex({ dims: 2 }); const a = v.add(Uint32Array.of(1, 2), Float32Array.of(1, 2, 3, 4)); const s = v.saveOffload(p, { fsync: false }); await a; if ((await s).bytes > 0) ok(); const l = await V.VectorIndex.loadOffload(p); if (l.size === 2) ok(); try { await V.VectorIndex.loadOffload(new F.Path('.obj/isweep-none/x.dyv')); leak('no rejection'); } catch (e) { if (e.code) ok(); else leak(e); }\n" },
    { "VectorIndex constructor", VC "const v = new V.VectorIndex({ dims: 4 }); if (v.dims === 4 && v.size === 0) ok();\n" },
    { "VectorIndex flat constructor", VC "const v = new V.VectorIndex({ dims: 3, index: 'flat', metric: 'cosine' }); if (v.index === 'flat') ok();\n" },
    { "ivfpq train, add, search and searchBatch", VC IVF "const r = await v.search(x.subarray(0, 2), 3); const b = await v.searchBatch(x.subarray(0, 8), 2, { nprobe: 2 }); if (v.trained && v.size === 256 && r.ids.length === 3 && b.counts[3] === 2) ok();\n" },
    { "ivfpq queued train and add", VC "const x = Float32Array.from({ length: 512 }, (_, i) => (i * 37 % 101) / 101); const v = new V.VectorIndex({ dims: 2, index: 'ivfpq', dyna: { nlist: 2 } }); const t = v.train(x), a = v.add(Uint32Array.of(1, 2), x.subarray(0, 4)), s = v.search(x.subarray(0, 2), 1); await t; await a; if ((await s).ids.length === 1 && v.size === 2) ok();\n" },
    { "flat queued add, add and search", VC "const x = new Float32Array(64 * 4096); const row = x.subarray(0, 4096); const v = new V.VectorIndex({ dims: 4096, index: 'flat' }); const a = v.add(Uint32Array.from({ length: 64 }, (_, i) => i), x), b = v.add(Uint32Array.of(5000), row), s = v.search(row, 1); await a; await b; if ((await s).ids.length === 1 && v.size === 65) ok();\n" },
    { "hnsw queued add, add and searchBatch", VC "const x = new Float32Array(64 * 32); const v = new V.VectorIndex({ dims: 32 }); const a = v.add(Uint32Array.from({ length: 64 }, (_, i) => i), x), b = v.add(Uint32Array.of(100), x.subarray(0, 32)), s = v.searchBatch(x.subarray(0, 64), 2); await a; await b; if ((await s).counts[1] === 2 && v.size === 65) ok();\n" },
    { "ivfpq save, mmap load and add", VC IVF "const F = await import('dyna:file'); const p = new F.Path('.obj/isweep-ivf.dyv'); v.save(p, { fsync: false }); const l = V.VectorIndex.load(p, { mmap: true }); await l.add(Uint32Array.from(ids, (i) => i + 1000), x); const r = await l.search(x.subarray(0, 2), 2); if (l.trained && l.size === 512 && r.ids.length === 2) ok();\n" },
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
    if (strncmp(name, "armed ", 6) == 0) {
        free(src);
        printf("  ok: [oom %s] control run with the armed refusals ended cleanly\n", name);
        isweep_case_done(1, "control run with the armed refusals ended cleanly");
        isweep_timeline(ISWEEP_PROG, name, "oom ok", isweep_now_ms() - c0);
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

static int wake_armed, wake_fired;

static int wake_handler(JSRuntime* rt, void* opaque)
{
    (void)rt;
    (void)opaque;
    if (!wake_armed)
        return 0;
    wake_armed = 0;
    wake_fired = 1;
    return 1;
}

static int wake_eval(JSContext* ctx, const char* src, int flags)
{
    JSValue v = JS_Eval(ctx, src, strlen(src), "<wake>", flags);
    if (flags == JS_EVAL_TYPE_MODULE)
        v = js_std_await(ctx, v);
    if (JS_IsException(v))
        return -1;
    JS_FreeValue(ctx, v);
    return 0;
}

static int wake_check(void)
{
    static const char setup[] =
        "const V = await import('dyna:vec');\n"
        "const x = Float32Array.from({ length: 8000 }, (_, i) => (i * 37 % 101) / 101);\n"
        "const v = new V.VectorIndex({ dims: 2, index: 'ivfpq', dyna: { nlist: 2 } });\n"
        "await v.train(x);\n"
        "const z = v.add(Uint32Array.from({ length: 4000 }, (_, i) => i), x);\n"
        "const a = v.add(Uint32Array.of(9000, 9001), x.subarray(0, 4));\n"
        "const b = v.search(x.subarray(0, 2), 1);\n"
        "globalThis.later = () => b.then((r) => { globalThis.settled = r.ids.length; }, () => { globalThis.settled = -1; });\n"
        "z.catch(() => {}); a.catch(() => {});\n";
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx;
    JSValue g, s;
    int32_t settled = 0;
    int rc, ok;
    js_std_set_worker_new_context_func(isweep_new_ctx);
    js_std_init_handlers(rt);
    ctx = isweep_new_ctx(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    JS_SetInterruptHandler(rt, wake_handler, NULL);
    ok = !wake_eval(ctx, setup, JS_EVAL_TYPE_MODULE);
    wake_armed = 1;
    rc = ok ? js_std_loop(ctx) : 0;
    ok = ok && wake_fired && rc != 0;
    JS_FreeValue(ctx, JS_GetException(ctx));
    ok = ok && !wake_eval(ctx, "later();", JS_EVAL_TYPE_GLOBAL) && !js_std_loop(ctx);
    g = JS_GetGlobalObject(ctx);
    s = JS_GetPropertyStr(ctx, g, "settled");
    if (JS_ToInt32(ctx, &settled, s))
        settled = 0;
    JS_FreeValue(ctx, s);
    JS_FreeValue(ctx, g);
    ok = ok && settled == 1;
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
    printf("  %s: [an interrupted queue head wakes the next call] fired %d, settled %d\n", ok ? "ok" : "FAIL", wake_fired, (int)settled);
    return ok ? 0 : 1;
}

int main(int argc, char** argv)
{
    size_t i;
    long max_n = getenv("ISWEEP_MAX") ? atol(getenv("ISWEEP_MAX")) : 20000;
    int rc, wake;
    rc = isweep_enter(argc, argv);
    if (rc != ISWEEP_PARENT)
        return rc;
    alarm(1200);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        if (strncmp(cases[i][0], "armed ", 6) != 0)
            isweep_case(cases[i][0], cases[i][1], max_n);
    if (!getenv("ISWEEP_NO_OOM"))
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
            oom_case(cases[i][0], cases[i][1]);
#ifndef ISWEEP_ASAN
    printf("  skip: [oom armed cases] need the sanitizer build allocator\n");
#endif
    wake = wake_check();
    isweep_leave_workdir();
    rc = isweep_report("vec_isweep");
    printf("vec_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails || wake ? 1 : 0;
}

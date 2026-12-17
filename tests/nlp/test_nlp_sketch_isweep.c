// covers: c:src/modules/nlp/nlp-sketch.c c:src/modules/nlp/nlp-lsh.c
// Rule 18 for dyna:nlp MinHash, MinHashLSH and SimHash (own target: test-nlp-isweep runs near its alarm), the two sweeps of tests/nlp/test_nlp_batch_isweep.c:
//  interrupt: fired once at poll N for every N; option and element getters run JS and long rows poll inside the feature extractor and the hash blocks, so a native
//             that swallows the uncatchable exception and goes on fails the case;
//  oom:       engine allocation N refused once (about 200 points per case): element strings, result arrays, bigints and promise capabilities. The kernel and
//             textk allocations are refused in tests/nlp/test_sketchk.c.
//  sizing:    LSH isweep cases cap at n=600 (shrunk from 3000) with a compact fill loop so ASan shards stay under alarm(1800) under parallel gate load.
// Usage: test_nlp_sketch_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#define NS "const N = await import('dyna:nlp'); const E = new TextEncoder(); const L = 'ab cd ef '.repeat(5000); const eq = (x, y) => String(x) === String(y);\n"

static const char* const cases[][2] = {
    { "sketch single and option getters", NS "let n = 0; const spin = () => { for (let i = 0; i < 50; i++) n++; }; const o = { get feature() { spin(); return 'word'; }, get size() { spin(); return { valueOf() { spin(); return 2; } }; }, get seed() { spin(); return 5n; }, get numHashes() { spin(); return 32; } }; const m = N.MinHash('ab cd ef gh', o); if (m.length === 32) ok(); if (eq(N.MinHash(E.encode('ab cd ef gh'), o), m)) ok(); if (typeof N.SimHash('ab \\u00e9 \\ud800 cd', { get size() { spin(); return 1; } }) === 'bigint') ok(); if (N.SimHash(L) === N.SimHash(E.encode(L))) ok();\n" },
    { "sketch errors thrown and caught", NS "const SENT = new Error('s'); let n = 0; const t = (f, cls) => { try { f(); leak('no throw'); } catch (e) { if (cls === null ? e === SENT : e instanceof cls) n++; else leak(e); } }; t(() => N.SimHash(5), TypeError); t(() => N.MinHash(Uint8Array.of(255)), RangeError); t(() => N.SimHash('a', { size: 17 }), RangeError); t(() => N.MinHash('a', { nope: 1 }), TypeError); t(() => N.MinHash('a', { get seed() { throw SENT; } }), null); t(() => N.MinHash('a', { feature: 'x' }), RangeError); t(() => N.SimHashOfHashes(new BigUint64Array(2), new Int32Array(3)), RangeError); t(() => N.MinHashOfHashes([1n]), TypeError); t(() => N.MinHashJaccard(new Uint32Array(2), new Uint32Array(3)), RangeError); t(() => N.SimHashBatch(['a', 5]), TypeError); t(() => N.SimHashBatch(['a', Uint8Array.of(255)]), RangeError); t(() => N.SimHashBatch(new Proxy(['a'], { get(x, k) { if (k === '0') throw SENT; return x[k]; } })), null); if (n === 12) ok();\n" },
    { "sketch of hashes and jaccard", NS "const h = new BigUint64Array(40000).fill(7n); for (let i = 0; i < 8; i++) h[i * 4000] = BigInt(i); const w = new Int32Array(40000).fill(1); const m = N.MinHashOfHashes(h, { numHashes: 64 }); if (m.length === 64 && N.MinHashJaccard(m, m) === 1) ok(); if (N.SimHashOfHashes(h) === N.SimHashOfHashes(h, w)) ok(); if (N.MinHashOfHashes(h, { get numHashes() { for (let i = 0; i < 50; i++); return 16; } }).length === 16) ok();\n" },
    { "sketch batch element getters run JS", NS "let n = 0; const spin = () => { for (let i = 0; i < 50; i++) n++; }; const inputs = ['ab cd', L, E.encode('\\u00e9 cd'), '\\u4e2d \\u6587']; Object.defineProperty(inputs, 0, { get() { spin(); return 'ab cd'; } }); const o = { get numHashes() { spin(); return 16; } }; const m = N.MinHashBatch(inputs, o); if (m.length === 64 && eq(m.subarray(0, 16), N.MinHash('ab cd', { numHashes: 16 }))) ok(); const s = N.SimHashBatch(inputs); if (s.length === 4 && s[1] === N.SimHash(L)) ok(); if (N.SimHashBatch([]).length === 0 && N.MinHashBatch([]).length === 0) ok();\n" },
    { "sketch long rows interrupted", NS "const a = [L, E.encode(L), L + '\\u00e9']; const b = N.SimHashBatch(a); if (b.length === 3 && b[0] === b[1]) ok(); if (N.MinHashBatch(a, { feature: 'char', size: 4, numHashes: 16 }).length === 48) ok(); if (N.MinHash(L, { numHashes: 16 }).length === 16) ok();\n" },
    { "sketch offload resolves", NS "const a = [L, E.encode('ab \\u00e9'), '', L + 'x']; const want = N.MinHashBatch(a, { numHashes: 16 }); const p = N.MinHashBatchOffload(a, { numHashes: 16 }); const q = N.SimHashBatchOffload(a); if (eq(await p, want)) ok(); if (eq(await q, N.SimHashBatch(a))) ok(); if ((await N.SimHashBatchOffload([])).length === 0) ok();\n" },
    { "sketch offload overwrite and collect in flight", NS "const mk = () => [L + '\\u00e9', E.encode(L), 'ab cd']; const want = N.SimHashBatch(mk()); const a = mk(); const p = N.SimHashBatchOffload(a); a[1].fill(255); a[1].buffer.transfer(); a.length = 0; const noise = []; for (let i = 0; i < 64; i++) noise.push('z'.repeat(500) + i); if (eq(await p, want)) ok();\n" },
    { "sketch offload rejections", NS "const SENT = new Error('s'); let n = 0; const r = async (p, cls) => { try { await p; leak('no rejection'); } catch (e) { if (cls === null ? e === SENT : e instanceof cls) n++; else leak(e); } }; await r(N.SimHashBatchOffload(['a', 5]), TypeError); await r(N.MinHashBatchOffload(['a', Uint8Array.of(255)]), RangeError); await r(N.SimHashBatchOffload(['a'], { get size() { throw SENT; } }), null); await r(N.MinHashBatchOffload(5), TypeError); if (n === 4) ok();\n" },
    { "lsh build query rebuild and option getters", NS "let n = 0; const spin = () => { for (let i = 0; i < 50; i++) n++; }; const x = new N.MinHashLSH({ get numHashes() { spin(); return 16; }, get seed() { spin(); return 5n; }, get bands() { spin(); return { valueOf() { spin(); return 4; } }; }, get rows() { spin(); return 4; } }); const s = new Uint32Array(300 * 16); for (let k = 0; k < 300; k++) s.fill(k % 7, k * 16, k * 16 + 16); const ids = new Uint32Array(300); for (let i = 0; i < 300; i++) ids[i] = i; x.add(1000n, s.subarray(0, 16)); x.addMany(ids, s); if (x.size === 301 && x.has(299) && x.query(s.subarray(0, 16)).length === 44) ok(); const q = x.queryMany(s.subarray(0, 32)); if (q.offsets[2] === 87 && q.ids.length === 87) ok(); for (let i = 0; i < 250; i++) x.remove(i); if (x.size === 51 && x.query(s.subarray(0, 16)).length === 8) ok(); x.close(); if (x.closed) ok();\n" },
    { "lsh errors thrown and caught", NS "const SENT = new Error('s'); let n = 0; const t = (f, cls) => { try { f(); leak('no throw'); } catch (e) { if (cls === null ? e === SENT : e instanceof cls) n++; else leak(e); } }; const x = new N.MinHashLSH({ numHashes: 16 }); const s = new Uint32Array(16); x.add(1, s); t(() => new N.MinHashLSH({ nope: 1 }), TypeError); t(() => new N.MinHashLSH({ get seed() { throw SENT; } }), null); t(() => new N.MinHashLSH({ threshold: 2 }), RangeError); t(() => x.add(1, s), RangeError); t(() => x.add('1', s), TypeError); t(() => x.add(2, new Uint32Array(3)), RangeError); t(() => x.add(2, new Uint32Array(16).fill(0xffffffff)), RangeError); t(() => x.addMany(new Uint32Array([2, 1]), new Uint32Array(32)), RangeError); t(() => x.addMany([2], s), TypeError); t(() => x.query(5), TypeError); t(() => x.queryMany(new Uint32Array(3)), RangeError); t(() => x.has({}), TypeError); if (n === 12 && x.size === 1 && !x.has(2)) ok();\n" },
    { "lsh save and load", NS "const F = await import('dyna:file'); const d = F.makeTempDir('lsh-oom-'); try { const x = new N.MinHashLSH({ numHashes: 16 }); const s = new Uint32Array(40 * 16).map((_, i) => i % 13); const ids = new Uint32Array(40).map((_, i) => i); x.addMany(ids, s); const p = d.join('f'); x.save(p, { fsync: false }); await x.saveOffload(p, { get fsync() { return false; } }); const y = N.MinHashLSH.load(p); const z = await N.MinHashLSH.loadOffload(p, { verify: true }); const q = s.subarray(0, 16); if (y.size === 40 && z.size === 40 && eq(y.query(q), x.query(q)) && eq(z.query(q), x.query(q))) ok(); } finally { F.removeAll(d); }" },
    { "lsh long addMany and queryMany", NS "const x = new N.MinHashLSH(); const n = 600, s = new Uint32Array(n * 128), ids = new BigUint64Array(n); for (let i = 0; i < n; i++) { ids[i] = BigInt(i); s.fill(i, i * 128, (i + 1) * 128); } x.addMany(ids, s); if (x.size === n) ok(); const q = x.queryMany(s); if (q.ids.length === n && q.offsets[n] === n) ok();\n" },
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
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        alarm(1800);
        isweep_case(cases[i][0], cases[i][1], max_n);
    }
    if (!getenv("ISWEEP_NO_OOM"))
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            alarm(1800);
            oom_case(cases[i][0], cases[i][1]);
        }
    isweep_leave_workdir();
    rc = isweep_report("nlp_sketch_isweep");
    printf("nlp_sketch_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}

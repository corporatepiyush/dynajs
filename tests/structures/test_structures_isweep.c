// covers: c:src/modules/structures/structures-batch.c c:src/modules/structures/structures-topk.c c:src/modules/structures/structures-tdigest.c c:src/modules/structures/structures-heap.c c:src/modules/structures/structures-lru.c c:src/modules/structures/structures-deque.c c:src/modules/structures/structures-ring-buffer.c c:src/modules/structures/structures-list.c c:src/modules/structures/structures-min-max-heap.c c:src/modules/structures/structures-indexed-heap.c c:src/modules/structures/structures-xarray.c c:src/modules/structures/structures-union-find.c c:src/modules/structures/structures-fenwick.c c:src/modules/structures/structures-segment-tree.c c:src/modules/structures/structures-interner.c c:src/core/ds/ds-union-find.c c:src/core/ds/ds-fenwick.c c:src/core/ds/ds-segment-tree.c c:src/core/ds/ds-heap.c c:src/core/ds/ds-lru.c c:src/modules/structures/structures-u32-cursor.c c:src/modules/structures/structures-bitset.c c:src/modules/structures/structures-roaring-bitmap.c c:src/core/ds/ds-bitset.c c:src/core/ds/ds-roaring-bitmap.c c:src/core/ds/ds-hyperloglog.c -- the DS1a batch/protocol API under a one-shot interrupt and failing allocations
// Two sweeps per case (tests/posix/test_posix_isweep.c is the template):
//  interrupt: tests/lib/dyn-isweep.h fires the interrupt once at poll N for every N; every place the batch API runs JS (heap comparators
//             during popMany/drainInto/topN/equals, iterables read by ds_vals_collect and their return() on a limit error, onEvict over
//             an eviction chain, sizeCalculation, fetch loaders and their reactions) must keep the interrupt uncatchable: no cleanup JS
//             (iterator return, comparator re-push) may run after it, and fetch must not leave the interrupt as a rejection;
//  oom:       tests/lib/dyn-oomrt.h refuses allocation N once (about 200 points per case), counting the runtime allocator and the
//             dyn_ds_* allocator (dyn_ds_set_allocator) on one countdown so the kernels and wrappers fail too; each run must end without a crash and, when it
//             ends normally, with no exception left pending (the log arrays, snapshot iterators, typed outputs and the inflight map allocate).
// Usage: test_structures_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"
#include "core/ds/ds-alloc.h"

static void* sw_ds_malloc(size_t n)
{
    if (oomrt_fail_at > 0 && --oomrt_fail_at == 0) {
        oomrt_refused++;
        return NULL;
    }
    return malloc(n);
}

static void* sw_ds_realloc(void* p, size_t n)
{
    if (oomrt_fail_at > 0 && --oomrt_fail_at == 0) {
        oomrt_refused++;
        return NULL;
    }
    return realloc(p, n);
}

#define ST "const S = await import('dyna:structures');\n"

static const char* const cases[][2] = {
    { "heap comparator popMany drainInto", ST "const h = new S.Heap((a, b) => a - b); h.pushMany([9, 3, 7, 1, 5, 8, 2, 6, 4]); const p = h.popMany(3); if (p.join() === '1,2,3') ok(); const t = new Float64Array(3); if (h.drainInto(t) === 3 && t[0] === 4) ok(); if (h.size === 3) ok();\n" },
    { "heap comparator topN toSortedArray equals", ST "const c = (a, b) => b - a; const h = S.Heap.from([5, 1, 4, 2, 3], c); if (h.topN(2).join() === '5,4') ok(); if (h.toSortedArray().length === 5) ok(); if (h.equals(h.clone())) ok(); if (h.pushPop(9) === 9 && h.replace(0) === 5) ok();\n" },
    { "batch input from a generator", ST "function* g(n) { for (let i = 0; i < n; i++) yield i; } const d = new S.Deque(); d.pushBackMany(g(40)); d.pushFrontMany(g(5)); if (d.length === 45) ok(); const r = S.RingBuffer.from(g(30), 8); if (r.length === 8) ok(); const l = S.List.from(g(20)); if ([...l.rvalues()].length === 20) ok(); const m = S.MinMaxHeap.from(g(20)); if (m.popMaxMany(2).join() === '19,18') ok();\n" },
    { "iterator closed on a throw", ST "let closed = 0; const src = { [Symbol.iterator]() { let i = 0; return { next() { if (i === 5) throw new Error('x'); return { value: i++, done: false }; }, return() { closed++; return {}; } }; } }; try { new S.Deque().pushBackMany(src); leak('no throw'); } catch (e) { if (e.message === 'x') ok(); else leak(e); }\n" },
    { "indexed heap and xarray batches", ST "function* ids() { for (let i = 0; i < 30; i++) yield i; } const q = S.IndexedHeap.from(ids(), [...ids()].map(i => 30 - i)); if (q.decreaseKeyMany(ids(), [...ids()].map(i => i)) > 0) ok(); if (q.topN(3).length === 3 && q.popMany(2).length === 2) ok(); const x = S.XArray.from([...ids()].map(i => [i * 3, 'v' + i])); x.mark(3, 1); if (x.getMany(ids()).length === 30 && x.findMarked(1).length === 1) ok(); if ([...x.rentries()].length === 30) ok();\n" },
    { "lru eviction chain with onEvict", ST "let ev = 0; const c = new S.LRU(100, { maxSize: 10, sizeCalculation: (v) => v.length, onEvict: () => { ev++; } }); c.setMany(['a', 'b', 'c', 'd'], ['aa', 'bb', 'cc', 'dd']); c.set('e', 'eeeeeeeee'); if (ev === 4) ok(); if (c.getMany(['e', 1, 2n]).length === 3) ok(); if ([...c].length === 1) ok();\n" },
    { "lru fetch dedupe and rejection", ST "const c = new S.LRU(8); let n = 0; const p = c.fetch(1, async (k) => { n++; await tick(); return k + 1; }); const q = c.fetch(1, () => 0); if (p === q) ok(); if (await p === 2 && n === 1) ok(); await c.fetch('e', async () => { throw new Error('no'); }).then(() => leak('resolved'), (e) => { if (e.message === 'no') ok(); else leak(e); }); if (await c.fetch('s', () => 7) === 7) ok();\n" },
    { "lru fetch loader throws synchronously", ST "const c = new S.LRU(8); await c.fetch('k', () => { throw new RangeError('sync'); }).then(() => leak('resolved'), (e) => { if (e instanceof RangeError) ok(); else leak(e); }); if (!c.has('k')) ok();\n" },
    { "lru serialize v2 and from", ST "const c = S.LRU.from([[1, 'a'], ['1', 'b'], [1n, 'c']]); const b = S.LRU.deserialize(c.serialize()); if (b.equals(c)) ok(); if (b.clone().size === 3) ok();\n" },
    { "union find batches", ST "function* g() { for (let i = 0; i < 40; i++) yield i % 7; } const u = S.UnionFind.from(g()); if (u.count === 7) ok(); if (u.unionMany(g(), g()) >= 0) ok(); if (u.connectedMany(g(), g()).length === 40 && u.findMany(g()).length === 40) ok(); if (u.setSize(1) >= 1) ok(); if (u.components().length === u.count) ok(); if ([...u.entries()].length === 40 && u.clone().equals(u)) ok(); if (S.UnionFind.deserialize(u.serialize()).equals(u)) ok(); u.clear(); u.shrinkToFit(); if (u.count === 40) ok();\n" },
    { "fenwick batches", ST "function* g() { for (let i = 0; i < 40; i++) yield i; } const f = S.Fenwick.from(g()); f.updateMany(g(), g()); if (f.prefixSumMany(g()).length === 40 && f.rangeQueryMany(g(), g()).length === 40) ok(); if (f.lowerBound(10) >= 0 && f.upperBound(10) >= 0) ok(); if ([...f.rentries()].length === 40 && f.toArray().length === 40) ok(); if (f.copyInto(new Float64Array(5), 3) === 5) ok(); if (S.Fenwick.deserialize(f.serialize()).equals(f.clone())) ok();\n" },
    { "segment tree batches", ST "function* g() { for (let i = 0; i < 40; i++) yield i; } const s = S.SegTree.from(g(), 'min'); s.updateMany(g(), g()); if (s.rangeQueryMany(g(), g()).length === 40) ok(); if ([...s.entries()].length === 40 && s.toArray().length === 40) ok(); if (s.copyInto(new Float64Array(5), { valueOf: () => 3 }) === 5) ok(); if (S.SegTree.deserialize(s.serialize()).equals(s.clone()) && s.op === 'min') ok();\n" },
    { "interner internMany atomic batch", ST "const t = new S.Interner(); function* g() { for (let i = 0; i < 60; i++) yield 'k' + (i % 50); } if (t.internMany(Array.from(g())).length === 60 && t.size === 50) ok(); try { t.internMany(['new', 5]); } catch (e) { if (e instanceof TypeError) ok(); else if (e.name !== 'TypeError') throw e; } if (t.size === 50) ok();\n" },
    { "bitset and roaring live cursors at every point", ST "const b = S.BitSet.from([1, 5, 9, 64, 65]); const got = []; const it = b.entries(); let errs = 0; for (;;) { let r; try { r = it.next(); } catch (e) { if (++errs > 3) throw e; continue; } if (r.done) break; got.push(r.value[0]); if (r.value[0] === 5) b.set(70); } if (got.join() === '1,5,9,64,65,70') ok(); else leak('cursor ' + got); const r = new S.RoaringBitmap([3, 1, 70000, 2 ** 31]); if ([...r.rentries()].length === 4) ok(); if ([...r.values()].join() === '1,3,70000,2147483648') ok(); if ([...b.rvalues()].length === 6 && b.toArray().length === 6 && r.toArray().length === 4) ok();\n" },
    { "topk evictions list clone and tdigest round trip", ST "const t = new S.TopK(3); let ev = 0; for (let i = 0; i < 12; i++) if (t.add('key-' + i, 1 + (i % 4)) !== undefined) ev++; if (ev === 9 && t.size === 3) ok(); if (t.list().length === 3 && t.clone().equals(t)) ok(); if (S.TopK.deserialize(t.serialize()).equals(t)) ok(); const d = new S.TDigest(50); d.addMany([1, 2, 3, 4, 5, 6, 7, 8]); const e = S.TDigest.deserialize(d.serialize()); if (e.quantile(0.5) === d.quantile(0.5) && e.cdf(9) === 1) ok();\n" },
    { "array-like sources and a shared explicit sketch seed", ST "const b = S.BitSet.from({ length: 5, 0: 1, 1: 7, 2: 9, 3: 64, 4: 1000 }); if (b.count === 5) ok(); const h1 = new S.HyperLogLog(10), h2 = new S.HyperLogLog(10, { seed: h1.seed }); h1.addMany({ length: 3, 0: 'a', 1: 'b', 2: 'c' }); h2.merge(h1); if (h2.count() > 2) ok(); const r = S.RoaringBitmap.from({ length: 3, get 0() { return 4; }, 1: 5, 2: 6 }); if (r.size === 3) ok(); try { S.BitSet.from({ length: 2 ** 40 }); leak('no throw'); } catch (e) { if (e instanceof RangeError) ok(); else throw e; }\n" },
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
    step = points > 0 && total > points && !strstr(name, "every point") ? total / points : 1;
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
    dyn_ds_set_allocator(sw_ds_malloc, sw_ds_realloc, NULL);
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
    rc = isweep_report("structures_isweep");
    printf("structures_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}

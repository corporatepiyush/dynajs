// covers: contract dyna:mmapds.* -- Systems stress (multi-slab eviction, file locks, crash dirty recovery, shutdown in-flight jobs), SyntaxTree torture, and all-46-class contracts
import { describeModule } from "dyna:test";
import * as rawMmapds from "dyna:mmapds";
import * as fs from "dyna:file";
import * as sys from "dyna:sys";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";

const { Path } = fs;
const { mmapds, mode, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "systems");
const m = describeModule("dyna:mmapds");
const tmpBase = mdsTmpPath(`dyna_mmapds_sys_${mode}`);
fs.makeDir(new Path(tmpBase), { recursive: true });
let seq = 0;
const mkDir = (tag) => new Path(`${tmpBase}/${tag}_${++seq}`);

m.test(`Multi-slab (> 128 MiB) CLOCK eviction across 3 slabs under concurrent reads [${mode}]`, async (t) => {
    // Allocate > 128 MiB across 3 slabs using 4 MiB partitions (36 partitions = 144 MiB > 2 * 64 MiB slabs)
    const dir = mkDir("multislab");
    const opts = isDisk
        ? { path: dir, partitionSize: 4 * 1024 * 1024, maxResidentBytes: 32 * 1024 * 1024 }
        : { partitionSize: 4 * 1024 * 1024, maxResidentBytes: 32 * 1024 * 1024 };
    const bt = new rawMmapds.BTree(opts);
    const body = "M".repeat(2100000);
    for (let blk = 0; blk < 36; blk++) {
        bt.set(blk * 10, `${blk}:${body}`);
    }
    const st = bt.mmapStats();
    t.ok(st.slabCount >= 3);
    t.eq(bt.size, 36);

    // Concurrent reads spanning all 3 slabs under tight maxResidentBytes
    const reads = [];
    for (let w = 0; w < 12; w++) {
        const lo = w * 30;
        const hi = lo + 29;
        reads.push(bt.scan(lo, hi, { limit: 100 }));
    }
    const pages = await Promise.all(reads);
    let totalFound = 0;
    for (const pg of pages) totalFound += pg.items.length;
    t.eq(totalFound, 36);

    for (let blk = 0; blk < 36; blk++) {
        const v = bt.get(blk * 10);
        t.ok(v && v.startsWith(`${blk}:`) && v.length === `${blk}:`.length + body.length);
    }
    await bt.evictCold();
    t.eq(await bt.verify(), true);

    if (isDisk) {
        await bt.persist({ full: false });
        bt.close();
        const ro = rawMmapds.BTree.open({ path: dir, readOnly: true, maxResidentBytes: 32 * 1024 * 1024 });
        t.eq(ro.size, 36);
        t.ok(ro.mmapStats().slabCount >= 3);
        const roReads = await Promise.all([
            ro.scan(0, 119, { limit: 100 }),
            ro.scan(120, 239, { limit: 100 }),
            ro.scan(240, 359, { limit: 100 }),
            ro.verify(),
        ]);
        t.eq(roReads[0].items.length + roReads[1].items.length + roReads[2].items.length, 36);
        t.eq(roReads[3], true);
        ro.close();
    } else {
        bt.close();
    }
});

m.test(`File-lock exclusion and dirty-store fail-closed crash recovery [${mode}]`, async (t) => {
    if (!isDisk) {
        t.ok(true);
        return;
    }
    const dir = mkDir("lock_excl");
    const w1 = new rawMmapds.BTree({ path: dir });
    w1.set(1, "alpha");
    await w1.persist();

    // Second writable open on same directory MUST fail with lock error
    t.throws(() => rawMmapds.BTree.open({ path: dir }));
    w1.close();

    // Multiple concurrent readOnly opens MUST succeed
    const r1 = rawMmapds.BTree.open({ path: dir, readOnly: true });
    const r2 = rawMmapds.BTree.open({ path: dir, readOnly: true });
    t.eq(r1.get(1), "alpha");
    t.eq(r2.get(1), "alpha");
    // Writable open while readOnly readers hold shared locks MUST fail
    t.throws(() => rawMmapds.BTree.open({ path: dir }));
    r1.close();
    r2.close();

    // Real crash simulation: child process mutates disk BTree and dies via SIGKILL without close()
    const crashDir = mkDir("crash_dirty");
    const crashScript = `${tmpBase}/crash_child.js`;
    fs.writeFile(crashScript, `
import { BTree } from "dyna:mmapds";
import { Path } from "dyna:file";
import * as sys from "dyna:sys";
import * as posix from "dyna:posix";
const bt = new BTree({ path: new Path(${JSON.stringify(String(crashDir))}) });
for (let i = 0; i < 50; i++) bt.set(i, "dirty_" + i);
posix.kill(sys.pid(), 9);
`);
    const exe = sys.args()[0];
    const cr = sys.exec(exe, [crashScript]);
    t.ok(cr.code !== 0);
    // Reopening unclean crashed directory MUST fail closed (MDS_ERR_DIRTY)
    let caughtMsg = "";
    try {
        const bad = rawMmapds.BTree.open({ path: crashDir, readOnly: true });
        bad.close();
    } catch (e) {
        caughtMsg = String(e && e.message ? e.message : e);
    }
    t.ok(/dirty/i.test(caughtMsg), `expected dirty error message, got: ${caughtMsg}`);
});

m.test(`Shutdown with in-flight 2-store async jobs (dyn_res_unlock_rt under ASan) [${mode}]`, async (t) => {
    const childScript = `${tmpBase}/shutdown_inflight.js`;
    fs.writeFile(childScript, `
import { SyntaxTree, BitSet, HyperLogLog, CountMinSketch, BloomFilter } from "dyna:mmapds";
import * as sys from "dyna:sys";
const N = 8000;
const p = new Uint32Array(N);
const k = new Uint16Array(N);
p[0] = 0xFFFFFFFF;
for (let i = 1; i < N; i++) { p[i] = i - 1; k[i] = i & 3; }
const a = new SyntaxTree({ columns: { parent: p, kind: k }, kinds: ["A", "B", "C", "D"] });
const b = new SyntaxTree({ columns: { parent: p, kind: k }, kinds: ["A", "B", "C", "D"] });
const bs1 = new BitSet();
const bs2 = new BitSet();
for (let i = 0; i < 5000; i++) { bs1.set(i * 13); bs2.set(i * 17); }
const h1 = new HyperLogLog({ precision: 12, seed: 1n });
const h2 = new HyperLogLog({ precision: 12, seed: 1n });
const c1 = new CountMinSketch({ width: 512, depth: 4, seed: 1n });
const c2 = new CountMinSketch({ width: 512, depth: 4, seed: 1n });
const bf1 = new BloomFilter({ bits: 32768, hashes: 5, seed: 1n });
const bf2 = new BloomFilter({ bits: 32768, hashes: 5, seed: 1n });
// Kick off 2-store async jobs and immediately exit runtime without awaiting
a.equals(b).catch(() => {});
bs1.or(bs2).catch(() => {});
h1.merge(h2).catch(() => {});
c1.merge(c2).catch(() => {});
bf1.merge(bf2).catch(() => {});
sys.exit(0);
`);
    const exe = sys.args()[0];
    const res = sys.exec(exe, [childScript]);
    t.eq(res.code, 0);
    t.ok(!String(res.stderr).includes("AddressSanitizer"));
    t.ok(!String(res.stderr).includes("Assertion"));
});

m.test(`Extreme SyntaxTree torture: 20k deep chain, 20k wide star, 255 roles, NUL/emoji, 32-way Promise.all [${mode}]`, async (t) => {
    // 1. 20,000-deep chain (verifies non-recursive builder + ancestor/find/join never overflow C stack)
    const N = 20000;
    const pChain = new Uint32Array(N);
    const kChain = new Uint16Array(N);
    pChain[0] = 0xFFFFFFFF;
    kChain[0] = 0;
    for (let i = 1; i < N; i++) { pChain[i] = i - 1; kChain[i] = (i === N - 1) ? 2 : 1; }
    const chain = new mmapds.SyntaxTree({ columns: { parent: pChain, kind: kChain }, kinds: ["Root", "Link", "Tip"] });
    t.eq(chain.size, N);
    t.eq(chain.depth(N - 1), N - 1);
    t.eq(chain.ancestorOfKind(N - 1, "Root"), 0);
    const tips = await chain.findInSubtree(0, { kind: "Tip" });
    t.eq(tips.length, 1);
    t.eq(tips[0], N - 1);
    const joins = await chain.subtreesJoin("Root", "Tip", { directOnly: true });
    t.eq(joins.length, 2);
    t.eq(joins[0], 0);
    t.eq(joins[1], N - 1);
    chain.close();

    // 2. 20,000-wide star + 1,024 kinds + 255 roles + embedded NUL & 4-byte UTF-8 emoji names
    const pStar = new Uint32Array(N);
    const kStar = new Uint16Array(N);
    const rStar = new Uint8Array(N);
    pStar[0] = 0xFFFFFFFF;
    kStar[0] = 0;
    rStar[0] = 0;
    for (let i = 1; i < N; i++) {
        pStar[i] = 0;
        kStar[i] = 1 + (i % 1023);
        rStar[i] = i % 255;
    }
    const kinds1k = Array.from({ length: 1024 }, (_, i) => i === 5 ? "k\0nul🚀" : `Kind_${i}`);
    const roles255 = Array.from({ length: 255 }, (_, i) => i === 7 ? "r\0nul✨" : `Role_${i}`);
    const star = new mmapds.SyntaxTree({ columns: { parent: pStar, kind: kStar, role: rStar }, kinds: kinds1k, roles: roles255 });
    t.eq(star.size, N);
    t.eq(star.children(0).length, N - 1);
    t.eq(star.kindName(4), "k\0nul🚀");
    t.eq(star.ofKind("k\0nul🚀").length, Math.floor((N - 1 - 4) / 1023) + 1);
    t.eq(star.childByRole(0, "r\0nul✨"), 7);

    // 32-way concurrent Promise.all stress
    const ops = [];
    for (let i = 0; i < 24; i++) ops.push(star.findInSubtree(0, { kind: 1 + i }));
    for (let i = 0; i < 4; i++) ops.push(star.subtreesJoin(0, 1 + i, { limit: 10 }));
    ops.push(star.equals(star), star.verify(), star.clone({ partitionSize: 65536 }), star.verify());
    const results = await Promise.all(ops);
    t.eq(results[28], true);
    t.eq(results[29], true);
    t.eq(results[30].size, N);
    results[30].close();
    t.eq(results[31], true);
    star.close();
});

m.test(`All-46-class cross-cutting contract sweep: argc<N (no exception lost), strict persist/open, TA hijack immunity [${mode}]`, async (t) => {
    const factories = [
        ["BTree", () => new rawMmapds.BTree(), ["get", "has", "set", "delete", "rank"]],
        ["BloomFilter", () => new rawMmapds.BloomFilter({ bits: 1024, hashes: 3 }), ["add", "mayContain"]],
        ["CountMinSketch", () => new rawMmapds.CountMinSketch({ width: 64, depth: 3 }), ["add", "count"]],
        ["HyperLogLog", () => new rawMmapds.HyperLogLog({ precision: 10 }), ["add"]],
        ["CuckooFilter", () => new rawMmapds.CuckooFilter({ capacity: 64 }), ["add", "mayContain", "delete"]],
        ["BitSet", () => new rawMmapds.BitSet(), ["set", "clear", "flip", "get", "nextSet"]],
        ["Fenwick", () => new rawMmapds.Fenwick({ size: 16 }), ["update", "get", "prefixSum", "rangeQuery", "lowerBound"]],
        ["SegTree", () => new rawMmapds.SegTree({ size: 16, op: "sum" }), ["update", "get", "rangeQuery"]],
        ["UnionFind", () => new rawMmapds.UnionFind({ size: 16 }), ["find", "union", "connected", "setSize"]],
        ["CSRGraph", () => new rawMmapds.CSRGraph({ nodes: 4, edges: [[0, 1], [1, 2]] }), ["neighbors", "degree"]],
        ["KDTree", () => new rawMmapds.KDTree({ points: [[0, 0], [1, 1]] }), ["nearest", "point"]],
        ["BKDTree", () => new rawMmapds.BKDTree({ values: new Float64Array([0, 0, 1, 1]), dims: 2 }), []],
        ["SuffixArray", () => new rawMmapds.SuffixArray({ text: "banana" }), ["count"]],
        ["RStarTree", () => new rawMmapds.RStarTree({ dims: 2 }), ["insert", "remove"]],
        ["RangeSet", () => new rawMmapds.RangeSet(), ["add", "remove", "contains"]],
        ["TDigest", () => new rawMmapds.TDigest({ compression: 50 }), ["add", "quantile"]],
        ["RoaringBitmap", () => new rawMmapds.RoaringBitmap(), ["add", "delete", "has", "addRange", "removeRange", "rank", "select"]],
        ["Interner", () => new rawMmapds.Interner(), ["intern", "lookup", "has", "get"]],
        ["Trie", () => new rawMmapds.Trie(), ["insert", "has", "delete", "hasPrefix"]],
        ["PatriciaTrie", () => new rawMmapds.PatriciaTrie(), ["set", "get", "has", "delete"]],
        ["XArray", () => new rawMmapds.XArray(), ["set", "get", "has", "delete", "mark", "isMarked", "eraseRange"]],
        ["InvertedIndex", () => new rawMmapds.InvertedIndex(), ["add", "remove", "has", "docLength", "docFreq"]],
        ["Graph", () => { const gg = new rawMmapds.Graph(); gg.addNode(); gg.addNode(); return gg; }, ["addEdge", "neighbors"]],
        ["LRU", () => new rawMmapds.LRU({ capacity: 8 }), ["get", "peek", "put", "delete"]],
        ["Multiset", () => new rawMmapds.Multiset(), ["add", "remove", "count"]],
        ["Multimap", () => new rawMmapds.Multimap(), ["put", "get", "delete"]],
        ["BiMap", () => new rawMmapds.BiMap(), ["set", "get", "keyOf", "delete"]],
        ["Table", () => new rawMmapds.Table(), ["put", "get", "has", "delete"]],
        ["ConsistentHash", () => new rawMmapds.ConsistentHash(), ["addNode", "removeNode", "getN"]],
        ["TopK", () => new rawMmapds.TopK({ k: 5 }), ["add", "count"]],
        ["Deque", () => new rawMmapds.Deque(), ["pushBack", "pushFront", "get"]],
        ["RingBuffer", () => new rawMmapds.RingBuffer({ capacity: 8 }), ["push", "get"]],
        ["List", () => new rawMmapds.List(), ["pushBack", "pushFront"]],
        ["Heap", () => new rawMmapds.Heap(), ["push"]],
        ["MinMaxHeap", () => new rawMmapds.MinMaxHeap(), ["push"]],
        ["IndexedHeap", () => new rawMmapds.IndexedHeap(), ["push", "priority", "has", "delete"]],
        ["SortedSet", () => new rawMmapds.SortedSet(), ["add", "has", "delete", "rank", "at"]],
        ["SortedMap", () => new rawMmapds.SortedMap(), ["set", "get", "has", "delete"]],
        ["RBTree", () => new rawMmapds.RBTree(), ["set", "get", "has", "delete"]],
        ["WBTree", () => new rawMmapds.WBTree(), ["set", "get", "has", "delete", "rank", "at"]],
        ["SkipList", () => new rawMmapds.SkipList(), ["set", "get", "has", "delete", "rank", "at"]],
        ["OrderedMap", () => new rawMmapds.OrderedMap(), ["set", "get", "has", "delete"]],
        ["RangeMap", () => new rawMmapds.RangeMap(), ["put", "get", "remove"]],
        ["IntervalTree", () => new rawMmapds.IntervalTree(), ["insert"]],
        ["ZSet", () => new rawMmapds.ZSet(), ["add", "incrBy", "score", "has", "delete"]],
        ["SyntaxTree", () => new rawMmapds.SyntaxTree({ columns: { parent: new Uint32Array([0xFFFFFFFF]), kind: new Uint16Array([0]) }, kinds: ["A"] }),
            ["kind", "parent", "end", "depth", "ofKind", "ancestorOfKind", "isAncestor", "childrenOfKind", "childByRole", "nearestAncestorAny"]],
    ];
    t.eq(factories.length, 46);

    for (const [name, make, methods] of factories) {
        const inst = make();
        // 1. Omitted-arg calls must NEVER trigger InternalError: exception lost
        for (const fnName of methods) {
            try {
                inst[fnName]();
            } catch (e) {
                t.ok(e && e.name !== "InternalError", `${name}.${fnName}() threw InternalError: ${e && e.message}`);
            }
        }
        // 2. Strict persist({ bogusOpt: true }) must reject
        let persistRej = false;
        try {
            await inst.persist({ bogusOpt: true });
        } catch (e) {
            persistRej = e && e.name !== "InternalError";
        }
        t.ok(persistRej, `${name}.persist({ bogusOpt: true }) must reject cleanly`);

        // 3. Static open() rejects flat positional args and unknown keys
        const Cls = rawMmapds[name];
        t.throws(() => Cls.open(mkDir(`badopen_${name}`)));
        t.throws(() => Cls.open(mkDir(`badopen2_${name}`), { readOnly: true }));
        t.throws(() => Cls.open({ path: mkDir(`badopen3_${name}`), bogusKey: 1 }));
        t.throws(() => new Cls({}, {}));
        inst.close();
    }

    // 4. Global TypedArray constructor hijack immunity across TypedArray-returning classes
    const origU32 = globalThis.Uint32Array;
    const origI32 = globalThis.Int32Array;
    const origF64 = globalThis.Float64Array;
    let hijacked = 0;
    const g = new rawMmapds.Graph();
    g.addNode();
    g.addNode();
    g.addEdge(0, 1);
    const rb = new rawMmapds.RoaringBitmap().add(1).add(2);
    const sa = new rawMmapds.SuffixArray({ text: "banana" });
    const rst = new rawMmapds.RStarTree({ dims: 2 }).insert([0, 0], [1, 1], 7);
    const ss = new rawMmapds.SortedSet().add(1).add(2);
    try {
        globalThis.Uint32Array = function FakeU32() { hijacked++; return {}; };
        globalThis.Int32Array = function FakeI32() { hijacked++; return {}; };
        globalThis.Float64Array = function FakeF64() { hijacked++; return {}; };
        t.ok(g.neighbors(0) instanceof origU32);
        t.ok((await g.bfs(0)) instanceof origI32);
        t.ok((await rb.scan(0, 10)).items instanceof origU32);
        t.ok((await sa.find("ana")) instanceof origU32);
        t.ok((await rst.search([0, 0], [2, 2])) instanceof origF64);
        t.ok((await ss.scan(0, 10)).items instanceof origF64);
        t.eq(hijacked, 0);
    } finally {
        globalThis.Uint32Array = origU32;
        globalThis.Int32Array = origI32;
        globalThis.Float64Array = origF64;
        g.close();
        rb.close();
        sa.close();
        rst.close();
        ss.close();
    }
});

await m.run();
try { fs.removeAll(new Path(tmpBase)); } catch (_) {}
cleanup();

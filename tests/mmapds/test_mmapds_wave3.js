// covers: contract dyna:mmapds.RoaringBitmap -- partitioned RoaringBitmap parity, ranges/rank/select/algebra/scan, disk persist
// covers: contract dyna:mmapds.Interner -- partitioned string Interner parity, internMany/lookupMany/getMany, disk persist
// covers: contract dyna:mmapds.Trie -- partitioned UTF-8 Trie parity, prefix/longestPrefix/delete, disk persist
// covers: contract dyna:mmapds.PatriciaTrie -- partitioned PatriciaTrie string/bytes/CIDR parity, disk persist
// covers: contract dyna:mmapds.XArray -- partitioned 64-bit sparse XArray with 3 marks parity, disk persist
// covers: contract dyna:mmapds.InvertedIndex -- partitioned BM25 InvertedIndex search/suggest/stopWords parity, disk persist
// covers: contract dyna:mmapds.Graph -- partitioned dynamic Graph + graphk analytics parity, disk persist

import { describeModule } from "dyna:test";
import * as rawMmapds from "dyna:mmapds";
import * as fs from "dyna:file";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";

const { mmapds, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "wave3");
const m = describeModule("dyna:mmapds");
const tmpRoot = mdsTmpPath("dyna_mmapds_wave3");

function mkPath(sub) {
    return new fs.Path(`${tmpRoot}/${sub}`);
}

function deepEq(t, a, b) {
    t.eq(JSON.stringify(a), JSON.stringify(b));
}

m.test("RoaringBitmap differential oracle + algebra + scan + disk persist", async (t) => {
    const ra = new Set();
    const rb = new Set();
    const p = mkPath("roar");
    const ma = new mmapds.RoaringBitmap({ path: p, partitionSize: 65536 });
    const mb = new mmapds.RoaringBitmap({ partitionSize: 65536 });

    const valsA = new Uint32Array(6000);
    for (let i = 0; i < 6000; i++) { valsA[i] = i * 3 + 10; ra.add(valsA[i]); }
    await ma.addMany(valsA);
    for (let x = 100000; x < 106000; x++) ra.add(x);
    ma.addRange(100000, 106000);
    for (let x = 102000; x < 103000; x++) ra.delete(x);
    ma.removeRange(102000, 103000);

    for (let x = 1000; x < 5000; x++) rb.add(x);
    mb.addRange(1000, 5000);
    for (let x = 104000; x < 108000; x++) rb.add(x);
    mb.addRange(104000, 108000);

    const sa = [...ra].sort((a, b) => a - b);
    let andC = 0;
    for (const x of rb) if (ra.has(x)) andC++;
    const orC = ra.size + rb.size - andC;
    const xorC = orC - andC;
    const andNotC = ra.size - andC;

    t.eq(ma.size, ra.size);
    t.eq(ma.min(), sa[0]);
    t.eq(ma.max(), sa[sa.length - 1]);
    t.eq(ma.rank(101000), sa.filter((x) => x <= 101000).length);
    t.eq(ma.select(0), sa[0]);
    t.eq(ma.select(5000), sa[5000]);
    t.eq(ma.rangeCardinality(1000, 105000), sa.filter((x) => x >= 1000 && x < 105000).length);
    t.eq(ma.andCardinality(mb), andC);
    t.eq(ma.orCardinality(mb), orC);
    t.eq(ma.xorCardinality(mb), xorC);
    t.eq(ma.andNotCardinality(mb), andNotC);
    t.eq(ma.intersects(mb), andC > 0);
    t.eq(ma.isSubsetOf(mb), andC === ra.size);
    t.ok(Math.abs(ma.jaccard(mb) - andC / orC) < 1e-12);

    const scanned = [];
    let after;
    for (;;) {
        const pg = await ma.scan(0, 1000, after === undefined ? { limit: 50 } : { after, limit: 50 });
        scanned.push(...pg.items);
        if (pg.done) break;
        after = pg.nextCursor;
    }
    deepEq(t, scanned, sa.filter((x) => x <= 1000));

    for (const x of rb) ra.add(x);
    const orSorted = [...ra].sort((a, b) => a - b);
    ma.or(mb);
    t.eq(ma.size, ra.size);
    deepEq(t, Array.from(await ma.toArray()), orSorted);

    await ma.persist();
    t.eq(await ma.verify(), true);
    ma.close();
    mb.close();

    if (isDisk) {
        const ro = mmapds.RoaringBitmap.open({ path: p, readOnly: true });
        t.eq(ro.size, ra.size);
        t.eq(ro.has(105000), ra.has(105000));
        t.throws(() => ro.add(1));
        ro.close();
    }
});

m.test("Interner differential oracle + batch + disk persist", async (t) => {
    const s2i = new Map();
    const i2s = [];
    const p = mkPath("interner");
    const mi = new mmapds.Interner({ path: p, partitionSize: 65536 });

    const strs = [];
    const rids = [];
    for (let i = 0; i < 1500; i++) {
        const s = `token_${i % 600}_suffix`;
        strs.push(s);
        let id = s2i.get(s);
        if (id === undefined) { id = i2s.length; s2i.set(s, id); i2s.push(s); }
        rids.push(id);
    }
    const mids = await mi.internMany(strs);
    t.eq(mi.size, i2s.length);
    deepEq(t, Array.from(mids), rids);
    deepEq(t, Array.from(await mi.lookupMany(["token_5_suffix", "missing", "token_599_suffix"])),
        [s2i.get("token_5_suffix"), -1, s2i.get("token_599_suffix")]);
    deepEq(t, await mi.getMany([0, 10, 599, 9999]), [i2s[0], i2s[10], i2s[599], undefined]);

    await mi.persist();
    t.eq(await mi.verify(), true);
    mi.close();

    if (isDisk) {
        const ro = mmapds.Interner.open({ path: p, readOnly: true });
        t.eq(ro.size, i2s.length);
        t.eq(ro.get(0), i2s[0]);
        t.eq(ro.lookup("token_42_suffix"), s2i.get("token_42_suffix"));
        ro.close();
    }
});

m.test("Trie & PatriciaTrie (string/bytes/CIDR) differential oracle + disk persist", async (t) => {
    const pt = mkPath("trie");
    const mt = new mmapds.Trie({ path: pt });
    const words = ["app", "apple", "application", "apt", "banana", "band", "cat", "café"];
    for (const w of words) mt.insert(w);
    t.eq(mt.size, words.length);
    t.eq(mt.has("apple"), true);
    t.eq(mt.hasPrefix("app"), true);
    t.eq(mt.hasPrefix("xyz"), false);
    t.eq(mt.longestPrefix("applications"), "application");
    deepEq(t, (await mt.keysWithPrefix("app")).sort(), ["app", "apple", "application"]);
    t.eq(mt.delete("apple"), true);
    t.eq(mt.size, words.length - 1);
    await mt.persist();
    t.eq(await mt.verify(), true);
    mt.close();
    if (isDisk) {
        const rot = mmapds.Trie.open({ path: pt, readOnly: true });
        t.eq(rot.has("application"), true);
        t.eq(rot.has("apple"), false);
        rot.close();
    }

    const pp = mkPath("patricia");
    const mp = new mmapds.PatriciaTrie({ path: pp });
    mp.set("a", { v: 1 }).set("ab", { v: 2 }).set("abc", { v: 3 }).set("abd", { v: 4 });
    t.eq(mp.size, 4);
    deepEq(t, mp.get("abc"), { v: 3 });
    deepEq(t, mp.longestPrefix("abcdef"), ["abc", { v: 3 }]);
    deepEq(t, await mp.withPrefix("ab"), [["ab", { v: 2 }], ["abc", { v: 3 }], ["abd", { v: 4 }]]);

    await mp.persist();
    t.eq(await mp.verify(), true);
    mp.close();
    if (isDisk) {
        const rop = mmapds.PatriciaTrie.open({ path: pp, readOnly: true });
        deepEq(t, rop.get("abc"), { v: 3 });
        rop.close();
    }

    const pc = mkPath("patricia_cidr");
    const mc = new mmapds.PatriciaTrie({ path: pc });
    mc.addCIDR("10.0.0.0/8", "corp").addCIDR("10.1.0.0/16", "eng").addCIDR("2001:db8::/32", "v6");
    t.eq(mc.matchIP("10.1.2.3"), "eng");
    t.eq(mc.matchIP("10.2.3.4"), "corp");
    t.eq(mc.matchIP("192.168.1.1"), undefined);
    t.eq(mc.matchIP("2001:db8::42"), "v6");
    t.eq(mc.deleteCIDR("10.1.0.0/16"), true);
    t.eq(mc.matchIP("10.1.2.3"), "corp");

    await mc.persist();
    t.eq(await mc.verify(), true);
    mc.close();
    if (isDisk) {
        const roc = mmapds.PatriciaTrie.open({ path: pc, readOnly: true });
        t.eq(roc.matchIP("10.1.2.3"), "corp");
        t.eq(roc.matchIP("2001:db8::42"), "v6");
        roc.close();
    }
});

m.test("XArray 64-bit sparse indices + 3 marks differential oracle + disk persist", async (t) => {
    const px = mkPath("xarray");
    const mx = new mmapds.XArray({ path: px });

    const bigIdx = 1n << 60n;
    mx.set(5, "five").set(100, { a: 1 }).set(500, "mid").set(bigIdx, "huge");
    t.eq(mx.size, 4);
    t.eq(mx.get(5), "five");
    t.eq(mx.get(bigIdx), "huge");

    mx.mark(5, 0, true);
    mx.mark(500, 0, true);
    mx.mark(100, 2, true);
    mx.set(5, "FIVE");
    t.eq(mx.isMarked(5, 0), true);
    deepEq(t, mx.next(6), [100, { a: 1 }]);
    deepEq(t, mx.nextMarked(0, 6), [500, "mid"]);
    deepEq(t, Array.from(await mx.findMarked(0, 0, 1000, 10)), [5, 500]);

    t.eq(mx.eraseRange(10, 200), 1);
    t.eq(mx.size, 3);

    await mx.persist();
    t.eq(await mx.verify(), true);
    mx.close();

    if (isDisk) {
        const rox = mmapds.XArray.open({ path: px, readOnly: true });
        t.eq(rox.get(bigIdx), "huge");
        t.eq(rox.isMarked(5, 0), true);
        rox.close();
    }
});

m.test("InvertedIndex BM25 differential oracle + disk persist", async (t) => {
    const opts = { k1: 1.2, b: 0.75, stopWords: ["the", "and"] };
    const pi = mkPath("invidx");
    const mi = new mmapds.InvertedIndex({ ...opts, path: pi });

    deepEq(t, mmapds.InvertedIndex.tokenize("Hello, World_42! Café"), ["hello", "world_42", "café"]);

    const docs = [
        [1, "The quick brown fox jumps over the lazy dog"],
        [2, "Fast fox and quick rabbit run through forest"],
        [3, "Lazy dog sleeps all day in the forest"],
        [4, "Database mmap engine with quick search and indexing"],
        [5, "Full text inverted index search with BM25 ranking"],
    ];
    for (const [id, txt] of docs) mi.add(id, txt);
    t.eq(mi.size, 5);
    t.ok(mi.termCount > 15);
    t.ok(mi.avgLength > 0);
    t.eq(mi.docFreq("fox"), 2);
    t.eq(mi.docLength(1), 7);

    const mOr = await mi.search("quick fox", { mode: "or", limit: 5 });
    t.eq(mOr.length, 3);
    t.ok(mOr[0][1] >= mOr[1][1] && mOr[1][1] >= mOr[2][1]);
    t.ok(new Set(mOr.map((x) => x[0])).has(1) && new Set(mOr.map((x) => x[0])).has(2));

    const mAnd = await mi.search("quick fox", { mode: "and", limit: 5 });
    t.eq(mAnd.length, 2);

    const mPfx = await mi.search("ind", { prefix: true, limit: 5 });
    t.eq(mPfx.length, 2);

    deepEq(t, await mi.suggest("fo", 5), [["forest", 2], ["fox", 2]]);

    t.eq(mi.remove(2), true);
    t.eq(mi.size, 4);
    t.eq(mi.docFreq("fox"), 1);

    await mi.persist();
    t.eq(await mi.verify(), true);
    mi.close();

    if (isDisk) {
        const roi = mmapds.InvertedIndex.open({ path: pi, readOnly: true });
        t.eq(roi.size, 4);
        t.eq((await roi.search("BM25", { limit: 3 }))[0][0], 5);
        roi.close();
    }
});

m.test("Graph dynamic + graphk analytics differential oracle + disk persist", async (t) => {
    const pg = mkPath("graph");
    const mg = new mmapds.Graph({ directed: true, weighted: true, path: pg });

    const edgeList = [
        [0, 1, 2.0, 1], [1, 2, 3.0, 1], [2, 3, 1.0, 2], [0, 2, 10.0, 0],
        [3, 4, 2.0, 1], [4, 5, 1.0, 0], [5, 3, 4.0, 0], [1, 4, 6.0, 1],
    ];
    for (const [u, v, w, ty] of edgeList) mg.addEdge(u, v, w, ty);
    t.eq(mg.nodeCount, 6);
    t.eq(mg.edgeCount, 8);
    t.eq(mg.hasEdge(0, 1), true);
    t.eq(mg.hasEdge(4, 0), false);
    deepEq(t, Array.from(mg.neighbors(0)), [1, 2]);

    deepEq(t, Array.from(await mg.bfs(0)), [0, 1, 2, 4, 3, 5]);
    t.eq((await mg.dfs(0)).length, 6);
    deepEq(t, Array.from(await mg.bfs(0, { types: 1 << 1 })), [0, 1, 2, 4]);
    const sp = await mg.shortestPath(0, 5);
    t.eq(sp.dist, 9);
    deepEq(t, Array.from(sp.path), [0, 1, 4, 5]);

    const mscc = await mg.stronglyConnectedComponents();
    t.eq(mscc.count, 4);
    t.eq(mscc.labels[3], mscc.labels[4]);
    t.eq(mscc.labels[4], mscc.labels[5]);

    const mpr = await mg.pageRank();
    let prSum = 0;
    for (let i = 0; i < 6; i++) { t.ok(mpr[i] > 0); prSum += mpr[i]; }
    t.ok(Math.abs(prSum - 1.0) < 1e-6);

    const mmf = await mg.maxFlow(0, 5);
    t.ok(Math.abs(mmf.value - 1.0) < 1e-12);

    const mtri = await mg.triangles();
    t.eq(mtri.total, 2);

    const mcore = await mg.coreNumbers();
    t.eq(mcore.length, 6);

    await mg.persist();
    t.eq(await mg.verify(), true);
    mg.close();

    if (isDisk) {
        const rog = mmapds.Graph.open({ path: pg, readOnly: true });
        t.eq(rog.nodeCount, 6);
        deepEq(t, await rog.shortestPath(0, 5), sp);
        rog.close();
    }
});

m.test("Cleanup temporary Wave 3 test directory", async (t) => {
    try { fs.removeAll(new fs.Path(tmpRoot)); } catch (_) {}
    t.ok(true);
});

try {
    await m.run();
} finally {
    cleanup();
}

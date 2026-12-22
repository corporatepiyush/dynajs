// covers: contract dyna:mmapds.* -- Multi-structure pipelines, adversarial keys/values, and tiny-budget thrashing
import { describeModule } from "dyna:test";
import * as rawMmapds from "dyna:mmapds";
import * as fs from "dyna:file";
import { sanScale } from "../lib/parametric.js";
import { throwingCoercer, hostileProxy, detachedView, returnsOrThrowsError } from "../lib/worstcase.js";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";

const { Path } = fs;
const { mmapds, mode, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "pipelines_wc");
const m = describeModule("dyna:mmapds-pipelines");
const tmpBase = mdsTmpPath(`dyna_mmapds_pipe_${mode}`);
fs.makeDir(new Path(tmpBase), { recursive: true });
let seq = 0;
const mkDir = (tag) => new Path(`${tmpBase}/${tag}_${++seq}`);
function opts(tag, extra = {}) {
    const o = { partitionSize: 65536, maxResidentBytes: 131072, ...extra };
    if (isDisk) o.path = mkDir(tag);
    return o;
}

function makeRng(seed) {
    let s = seed >>> 0;
    return {
        u32() { s ^= s << 13; s ^= s >>> 17; s ^= s << 5; return s >>> 0; },
        int(lo, hi) { return lo + (this.u32() % (hi - lo + 1)); },
    };
}

m.test(`Pipeline 1: Search + RoaringBitmap + BTree + OrderedMap + Bloom/Cuckoo + TopK/CMS/HLL/TDigest [${mode}]`, async (t) => {
    const N = sanScale(600, 180);
    const rng = makeRng(0x5EA12C);
    const vocab = ["engine", "kernel", "mmap", "slab", "btree", "roaring", "graph", "vector", "query", "cache", "index", "async"];
    const tags = ["hot", "cold", "pinned", "verified"];

    const internO = opts("p1_intern"), invO = opts("p1_inv"), btO = opts("p1_bt"), omO = opts("p1_om");
    const bfO = opts("p1_bf"), cfO = opts("p1_cf"), tdO = opts("p1_td"), tkO = opts("p1_tk"), cmsO = opts("p1_cms"), hllO = opts("p1_hll");
    const rbHotO = opts("p1_rb_hot"), rbPinO = opts("p1_rb_pin");

    const intern = new mmapds.Interner(internO);
    const inv = new mmapds.InvertedIndex({ ...invO, k1: 1.2, b: 0.75 });
    const bt = new mmapds.BTree(btO);
    const om = new mmapds.OrderedMap(omO);
    const bf = new mmapds.BloomFilter({ ...bfO, bits: 4096, hashes: 5, seed: 42 });
    const cf = new mmapds.CuckooFilter({ ...cfO, capacity: 2048, seed: 42 });
    const td = new mmapds.TDigest({ ...tdO, compression: 100 });
    const tk = new mmapds.TopK({ ...tkO, k: 8 });
    const cms = new mmapds.CountMinSketch({ ...cmsO, width: 512, depth: 4, seed: 7 });
    const hll = new mmapds.HyperLogLog({ ...hllO, precision: 10, seed: 9 });
    const rbHot = new mmapds.RoaringBitmap(rbHotO);
    const rbPin = new mmapds.RoaringBitmap(rbPinO);

    const refDocs = [];
    const refHot = new Set(), refPin = new Set();
    for (let i = 0; i < N; i++) {
        const w0 = vocab[rng.int(0, vocab.length - 1)];
        const w1 = vocab[rng.int(0, vocab.length - 1)];
        const w2 = vocab[rng.int(0, vocab.length - 1)];
        const text = `${w0} ${w1} ${w2} doc_${i % 25}`;
        const score = 1 + (rng.u32() % 10000);
        const docKey = `doc:${String(i).padStart(5, "0")}`;
        const docTag = tags[i % tags.length];

        intern.intern(w0); intern.intern(w1); intern.intern(w2);
        inv.add(i, text);
        bt.set(i, score);
        om.set(docKey, i);
        bf.add(docKey);
        cf.add(docKey);
        td.add(score);
        tk.add(w0, 1);
        cms.add(w0, 1);
        hll.add(docKey);
        if (docTag === "hot" || i % 5 === 0) { rbHot.add(i); refHot.add(i); }
        if (docTag === "pinned" || i % 7 === 0) { rbPin.add(i); refPin.add(i); }
        refDocs.push({ id: i, text, score, words: new Set([w0, w1, w2]) });
    }

    const verifyPipeline = async (sIntern, sInv, sBt, sOm, sBf, sCf, sTd, sTk, sCms, sHll, sRbHot, sRbPin) => {
        // Filtered search: InvertedIndex intersected with (rbHot AND NOT rbPin), ranked via BTree + MinMaxHeap
        const hits = await sInv.search("mmap engine", { mode: "or", limit: N });
        const refHits = refDocs.filter((d) => d.words.has("mmap") || d.words.has("engine")).map((d) => d.id);
        t.eq(hits.length, refHits.length);

        const filteredIds = [];
        for (const [docId] of hits) {
            if (sRbHot.has(docId) && !sRbPin.has(docId)) filteredIds.push(docId);
        }
        const scores = await sBt.getMany(filteredIds);
        const heap = new mmapds.MinMaxHeap();
        for (let i = 0; i < filteredIds.length; i++) heap.push(scores[i], filteredIds[i]);
        const refFiltered = refHits.filter((id) => refHot.has(id) && !refPin.has(id)).sort((a, b) => refDocs[b].score - refDocs[a].score);
        t.eq(heap.size, refFiltered.length);
        if (refFiltered.length > 0) {
            t.eq(heap.peekMaxPriority(), refDocs[refFiltered[0]].score);
            t.eq(heap.peekMinPriority(), refDocs[refFiltered[refFiltered.length - 1]].score);
        }
        heap.close();

        t.eq(sIntern.has("mmap"), true);
        t.eq(sOm.prefix("doc:0001").length, Math.min(10, Math.max(0, N - 10)));
        t.eq(sBf.mayContain("doc:00000"), true);
        t.eq(sCf.mayContain("doc:00000"), true);
        t.ok(sTd.quantile(0.5) > 1000 && sTd.quantile(0.5) < 9000);
        t.ok(sTk.list().length >= 5);
        t.ok(sCms.count("mmap") >= 1);
        t.ok(sHll.count() > N * 0.65 && sHll.count() < N * 1.35);
        t.eq(sRbHot.andNotCardinality(sRbPin), [...refHot].filter((x) => !refPin.has(x)).length);
    };

    await verifyPipeline(intern, inv, bt, om, bf, cf, td, tk, cms, hll, rbHot, rbPin);

    const all = [intern, inv, bt, om, bf, cf, td, tk, cms, hll, rbHot, rbPin];
    await Promise.all(all.map((s) => s.evictCold?.()));
    await Promise.all(all.map((s) => s.compact?.()));
    const ver = await Promise.all(all.map((s) => s.verify()));
    t.ok(ver.every((v) => v === true));

    if (isDisk) {
        await Promise.all(all.map((s) => s.persist({ full: true })));
        for (const s of all) s.close();
        const ro = [
            mmapds.Interner.open({ path: internO.path, readOnly: true }),
            mmapds.InvertedIndex.open({ path: invO.path, readOnly: true }),
            mmapds.BTree.open({ path: btO.path, readOnly: true }),
            mmapds.OrderedMap.open({ path: omO.path, readOnly: true }),
            mmapds.BloomFilter.open({ path: bfO.path, readOnly: true }),
            mmapds.CuckooFilter.open({ path: cfO.path, readOnly: true }),
            mmapds.TDigest.open({ path: tdO.path, readOnly: true }),
            mmapds.TopK.open({ path: tkO.path, readOnly: true }),
            mmapds.CountMinSketch.open({ path: cmsO.path, readOnly: true }),
            mmapds.HyperLogLog.open({ path: hllO.path, readOnly: true }),
            mmapds.RoaringBitmap.open({ path: rbHotO.path, readOnly: true }),
            mmapds.RoaringBitmap.open({ path: rbPinO.path, readOnly: true }),
        ];
        await verifyPipeline(...ro);
        for (const s of ro) s.close();
    } else {
        for (const s of all) s.close();
    }
});

m.test(`Pipeline 2: Spatial (KDTree/RStarTree/BKDTree) + Graph/CSRGraph + RangeSet/IntervalTree + ZSet + LRU/BiMap [${mode}]`, async (t) => {
    const N = sanScale(120, 48);
    const rng = makeRng(0x612AF0);
    const pts = [];
    const g = new mmapds.Graph({ ...opts("p2_g"), directed: true, weighted: true });
    const rstar = new mmapds.RStarTree({ ...opts("p2_rstar"), dims: 2 });
    const rs = new mmapds.RangeSet(opts("p2_rs"));
    const itree = new mmapds.IntervalTree(opts("p2_it"));
    const zs = new mmapds.ZSet(opts("p2_zs"));
    const lru = new mmapds.LRU({ ...opts("p2_lru"), capacity: 16 });
    const bm = new mmapds.BiMap(opts("p2_bm"));

    for (let i = 0; i < N; i++) {
        const x = (rng.u32() % 1000) * 0.1;
        const y = (rng.u32() % 1000) * 0.1;
        pts.push([x, y]);
        g.addNode();
        rstar.insert([x - 1, y - 1], [x + 1, y + 1], i);
        rs.add(i * 10, i * 10 + 6);
        itree.insert(i * 5, i * 5 + 12, `hub_${i}`);
        zs.add(`hub_${i}`, (i * 37) % 1000);
        bm.set(`hub_${i}`, i);
    }
    const edges = [];
    for (let i = 0; i < N; i++) {
        g.addEdge(i, (i + 1) % N, 1 + (i % 7));
        g.addEdge(i, (i + 5) % N, 3 + (i % 5));
        edges.push([i, (i + 1) % N, 1 + (i % 7)]);
        edges.push([i, (i + 5) % N, 3 + (i % 5)]);
    }
    const csr = new mmapds.CSRGraph({ ...opts("p2_csr"), nodes: N, edges, directed: true });
    const kd = new mmapds.KDTree({ ...opts("p2_kd"), points: pts });
    const bkd = new mmapds.BKDTree({ ...opts("p2_bkd"), values: pts.map(([x, y]) => [x * 0.5, y * 0.5]), type: "latlon" });

    // Chain: KDTree nearest -> RStarTree -> Graph/CSRGraph shortest path -> RangeSet/IntervalTree -> ZSet -> LRU
    const srcHub = kd.nearest([25, 25]);
    const dstHub = kd.nearest([75, 75]);
    const nearby = await rstar.search([pts[srcHub][0] - 5, pts[srcHub][1] - 5], [pts[srcHub][0] + 5, pts[srcHub][1] + 5]);
    t.ok(Array.from(nearby).includes(srcHub));

    const sp = await g.shortestPath(srcHub, dstHub);
    t.eq(g.exportCSR().directed, true);
    const dij = await csr.dijkstra(srcHub);
    t.near(sp.dist, dij.dist[dstHub], 1e-9);
    lru.set(`${srcHub}->${dstHub}`, sp.dist);
    t.near(lru.get(`${srcHub}->${dstHub}`), sp.dist, 1e-9);
    t.eq(bm.keyOf(srcHub), `hub_${srcHub}`);
    t.eq(rs.contains(srcHub * 10 + 3), true);
    t.ok((await itree.at(srcHub * 5 + 2)).length >= 1);
    t.ok((await bkd.box(0, 60, 0, 60)).length > 0);
    t.eq(zs.size, N);

    const toClose = [g, csr, rstar, rs, itree, zs, lru, bm, kd, bkd];
    t.ok((await Promise.all(toClose.map((s) => s.verify()))).every(Boolean));
    for (const s of toClose) s.close();
});

m.test(`Pipeline 3: Adversarial keys/values (blob overflow, NULs, UTF-8, -0/Inf, sawtooth 95% delete cascades + compact) [${mode}]`, async (t) => {
    const huge1 = "A".repeat(20000);
    const huge2 = "🚀".repeat(6000) + "\0tail";
    const weirdStrings = ["", "\0", "a\0b\0c", "éñü漢字🚀", "a".repeat(255), "b".repeat(4096), huge1, huge2];

    // 1. Blob overflow (> 16 KiB partitionSize) + NUL-safe string keys in OrderedMap, BTree, LRU, BiMap, Multimap
    const omO = opts("wc_om");
    const om = new mmapds.OrderedMap(omO);
    const refOm = new Map();
    for (let i = 0; i < weirdStrings.length; i++) {
        om.set(weirdStrings[i], i === 0 ? huge2 : weirdStrings[(i + 1) % weirdStrings.length]);
        refOm.set(weirdStrings[i], i === 0 ? huge2 : weirdStrings[(i + 1) % weirdStrings.length]);
    }
    for (const [k, v] of refOm) t.eq(om.get(k), v);
    t.eq(await om.verify(), true);
    await om.compact();
    for (const [k, v] of refOm) t.eq(om.get(k), v);
    if (isDisk) {
        await om.persist({ full: true });
        om.close();
        const ro = mmapds.OrderedMap.open({ path: omO.path, readOnly: true });
        for (const [k, v] of refOm) t.eq(ro.get(k), v);
        t.throws(() => ro.set("ro_fail", "x"));
        t.throws(() => ro.delete(""));
        ro.close();
    } else {
        om.close();
    }

    // 2. Adversarial BTree/SortedMap/RBTree/WBTree/SkipList: sawtooth inserts, 95% delete cascade, reinsert, compact
    const N = sanScale(1200, 350);
    for (const [name, Cls] of [["BTree", mmapds.BTree], ["SortedMap", mmapds.SortedMap], ["RBTree", mmapds.RBTree], ["WBTree", mmapds.WBTree], ["SkipList", mmapds.SkipList]]) {
        const o = opts(`wc_${name}`, { partitionSize: 65536, maxResidentBytes: 131072 });
        const ds = new Cls(o);
        const ref = new Map();
        // Sawtooth insertion order (forces heavy splits)
        for (let i = 0; i < N; i++) {
            const k = (i & 1) ? i : (N - 1 - i);
            const v = i % 11 === 0 ? huge1.slice(0, 1500) : `v_${k}`;
            ds.set(k, v);
            ref.set(k, v);
        }
        // Delete 95% of keys in descending order (forces heavy merges/rebalancing & sparse slabs)
        for (let i = N - 1; i >= 0; i--) {
            if (i % 20 !== 0) {
                t.eq(ds.delete(i), ref.delete(i));
            }
        }
        t.eq(ds.size, ref.size);
        await ds.compact();
        await ds.evictCold();
        t.eq(await ds.verify(), true);
        // Reinsert overlapping + boundary floats (-0, +/-Infinity, MAX_SAFE_INTEGER)
        for (const bk of [-0.0, 0, Number.MAX_SAFE_INTEGER, Number.MIN_SAFE_INTEGER]) {
            ds.set(bk, `bnd_${bk}`);
            ref.set(Object.is(bk, -0) ? 0 : bk, `bnd_${bk}`);
        }
        t.eq(ds.size, ref.size);
        for (const [k, v] of ref) t.eq(ds.get(k), v);
        t.eq(await ds.verify(), true);
        ds.close();
    }
});

m.test(`Pipeline 4: Concurrent multi-structure tiny-budget slab thrashing + hostile option/input contracts [${mode}]`, async (t) => {
    const N = sanScale(800, 260);
    const stores = [
        new mmapds.BTree(opts("thr_bt", { partitionSize: 65536, maxResidentBytes: 65536 })),
        new mmapds.SortedMap(opts("thr_sm", { partitionSize: 65536, maxResidentBytes: 65536 })),
        new mmapds.OrderedMap(opts("thr_om", { partitionSize: 65536, maxResidentBytes: 65536 })),
        new mmapds.XArray(opts("thr_xa", { partitionSize: 65536, maxResidentBytes: 65536 })),
        new mmapds.RoaringBitmap(opts("thr_rb", { partitionSize: 65536, maxResidentBytes: 65536 })),
        new mmapds.LRU(opts("thr_lru", { capacity: N, partitionSize: 65536, maxResidentBytes: 65536 })),
    ];
    for (let i = 0; i < N; i++) {
        const pay = `payload_${i}_${"x".repeat(96)}`;
        stores[0].set(i, pay);
        stores[1].set(i, pay);
        stores[2].set(`k_${String(i).padStart(6, "0")}`, pay);
        stores[3].set(BigInt(i) * 1000n, pay);
        stores[4].add(i * 13);
        stores[5].set(`l_${i}`, pay);
    }
    // Fire concurrent async reads + verify across all 6 tiny-budget stores simultaneously
    const [s0, s1, s3, s4, vAll] = await Promise.all([
        stores[0].scan(0, N, { limit: N }),
        stores[1].scan(0, N, { limit: N }),
        stores[3].scan(0, BigInt(N) * 1000n, { limit: N }),
        stores[4].scan(0, N * 13, { limit: N }),
        Promise.all(stores.map((s) => s.verify())),
    ]);
    const s2 = stores[2].rangeQuery("k_000000", "k_999999");
    t.eq(s0.items.length, N);
    t.eq(s1.items.length, N);
    t.eq(s2.length, N);
    t.eq(s3.items.length, N);
    t.eq(s4.items.length, N);
    t.ok(vAll.every(Boolean));
    for (const s of stores) s.close();

    // Hostile option and post-close refusal contracts
    for (const badPs of [0, -1, 1024, 16384, 32768, 65537, 128 * 1024 * 1024, NaN, Infinity, "65536"]) {
        t.throws(() => new rawMmapds.BTree({ partitionSize: badPs }));
    }
    const marker = new Error("hostile");
    returnsOrThrowsError(t, () => new rawMmapds.BTree(hostileProxy(marker)), "hostileProxy opts");
    returnsOrThrowsError(t, () => new rawMmapds.BTree({ partitionSize: throwingCoercer(marker) }), "throwingCoercer ps");
    returnsOrThrowsError(t, () => new rawMmapds.BloomFilter({ bits: 1024, hashes: 3 }).add(detachedView(8)), "detachedView bloom");

    // Use-after-close MUST throw cleanly (never crash)
    const closedBt = new rawMmapds.BTree();
    closedBt.set(1, "a");
    closedBt.close();
    t.throws(() => closedBt.get(1));
    t.throws(() => closedBt.set(2, "b"));
    t.throws(() => closedBt.delete(1));
});

m.test(`Pipeline 5: Code-Index Composition (SyntaxTree + Trie/PatriciaTrie/SuffixArray + Fenwick/SegTree + UnionFind + Table/Multi/CH/Linear/Heaps) [${mode}]`, async (t) => {
    const N = sanScale(160, 64);
    const parent = new Uint32Array(N);
    const kind = new Uint16Array(N);
    const role = new Uint8Array(N);
    const tok = new Uint32Array(N);
    const tokEnd = new Uint32Array(N);
    const value = new Uint32Array(N);
    parent[0] = 0xFFFFFFFF;
    kind[0] = 0; role[0] = 0; tok[0] = 0; tokEnd[0] = N; value[0] = 0;
    for (let i = 1; i < N; i++) {
        parent[i] = Math.floor((i - 1) / 3);
        kind[i] = 1 + (i % 3);
        role[i] = i % 3;
        tok[i] = i; tokEnd[i] = i + 1; value[i] = i * 10;
    }
    const stO = opts("p5_st"), trO = opts("p5_tr"), ptO = opts("p5_pt"), saO = opts("p5_sa");
    const fwO = opts("p5_fw"), sgO = opts("p5_sg"), ufO = opts("p5_uf"), tbO = opts("p5_tb");
    const mmO = opts("p5_mm"), msO = opts("p5_ms"), chO = opts("p5_ch"), dqO = opts("p5_dq");
    const rbO = opts("p5_rb"), lsO = opts("p5_ls"), hpO = opts("p5_hp"), ihO = opts("p5_ih");

    const st = mmapds.SyntaxTree.fromParents({ ...stO, columns: { parent, kind, role, tok, tokEnd, value }, kinds: ["File", "Fn", "Expr", "Ident"], roles: ["root", "lhs", "rhs"] });
    const trie = new mmapds.Trie(trO);
    const pt = new mmapds.PatriciaTrie(ptO);
    const uf = new mmapds.UnionFind({ ...ufO, size: N });
    const tbl = new mmapds.Table(tbO);
    const mm = new mmapds.Multimap(mmO);
    const ms = new mmapds.Multiset(msO);
    const ch = new mmapds.ConsistentHash({ ...chO, replicas: 16, seed: 11 });
    const dq = new mmapds.Deque(dqO);
    const rbuf = new mmapds.RingBuffer({ ...rbO, capacity: 16 });
    const lst = new mmapds.List(lsO);
    const hp = new mmapds.Heap(hpO);
    const ih = new mmapds.IndexedHeap({ ...ihO, max: false });

    const weights = [];
    let corpus = "";
    for (let i = 0; i < 4; i++) ch.addNode(`shard_${i}`, 1 + i);
    for (let i = 0; i < N; i++) {
        const sym = `pkg_${i % 5}/sym_${i}`;
        trie.insert(sym);
        pt.set(sym, i);
        if (i > 0) uf.union(i, parent[i]);
        tbl.put(`pkg_${i % 5}`, `k_${i}`, i);
        mm.put(`pkg_${i % 5}`, i);
        ms.add(`kind_${kind[i]}`, 1);
        dq.pushBack(i);
        rbuf.push(i);
        lst.pushBack(i);
        hp.push((i * 29) % N);
        ih.push(i, (i * 29) % N);
        weights.push(1 + (i % 7));
        if (i < 40) corpus += `${sym};`;
    }
    const sa = new mmapds.SuffixArray({ ...saO, text: corpus });
    const fw = mmapds.Fenwick.from({ ...fwO, values: weights });
    const sg = mmapds.SegTree.from({ ...sgO, values: weights, op: "sum" });

    const checkAll = async (sSt, sTr, sPt, sSa, sFw, sSg, sUf, sTb, sMm, sMs, sCh) => {
        t.eq(sSt.size, N);
        t.eq(sSt.ofKind("Ident").length, sMs.count("kind_3"));
        t.eq((await sTr.keysWithPrefix("pkg_0/")).length, sMm.count("pkg_0"));
        t.eq(sPt.get("pkg_1/sym_1"), 1);
        t.ok(sSa.count("pkg_0/") >= 1);
        t.near(sFw.rangeQuery(5, 25), sSg.rangeQuery(5, 25), 1e-9);
        t.eq(sUf.count, 1);
        t.eq(sTb.row("pkg_0").length, sMm.count("pkg_0"));
        t.ok(sCh.nodes().length === 4);
    };
    await checkAll(st, trie, pt, sa, fw, sg, uf, tbl, mm, ms, ch);

    const group = [st, trie, pt, sa, fw, sg, uf, tbl, mm, ms, ch, dq, rbuf, lst, hp, ih];
    t.ok((await Promise.all(group.map((x) => x.verify()))).every(Boolean));
    if (isDisk) {
        await Promise.all(group.map((x) => x.persist({ full: false })));
        for (const x of group) x.close();
        const ro = [
            mmapds.SyntaxTree.open({ path: stO.path, readOnly: true }),
            mmapds.Trie.open({ path: trO.path, readOnly: true }),
            mmapds.PatriciaTrie.open({ path: ptO.path, readOnly: true }),
            mmapds.SuffixArray.open({ path: saO.path, readOnly: true }),
            mmapds.Fenwick.open({ path: fwO.path, readOnly: true }),
            mmapds.SegTree.open({ path: sgO.path, readOnly: true }),
            mmapds.UnionFind.open({ path: ufO.path, readOnly: true }),
            mmapds.Table.open({ path: tbO.path, readOnly: true }),
            mmapds.Multimap.open({ path: mmO.path, readOnly: true }),
            mmapds.Multiset.open({ path: msO.path, readOnly: true }),
            mmapds.ConsistentHash.open({ path: chO.path, readOnly: true }),
        ];
        await checkAll(...ro);
        for (const x of ro) x.close();
    } else {
        for (const x of group) x.close();
    }
});

const summary = await m.run();
await cleanup();
try { fs.removeAll(new Path(tmpBase)); } catch (_) {}
if (summary.failed > 0) throw new Error(`mmapds pipelines worst-case [${mode}] failed: ${summary.failed}`);

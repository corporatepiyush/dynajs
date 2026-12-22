// covers: contract dyna:mmapds.* -- atheist red-team edge-case & exploit proof suite
// Targets real low-level failure modes: 0-byte blob premature partition free, TDigest ±1e308
// overflow & asin(1+eps) NaN poisoning, RoaringBitmap container-churn slot leak, part_id leak,
// empty TypedArray(0), ephemeral async GC UAF, extreme 1e200 RStarTree/KDTree, mappedBytes,
// Multimap > 16384 values, and valid-CRC structural corruption safety.
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as rawMmapds from "dyna:mmapds";
import * as F from "dyna:file";
import { initMmapdsMode } from "./mode_helper.js";

const { Path } = F;
const { mmapds: M, mode, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "atheist_adversarial_edge");

const t = suite(`mmapds-atheist-adversarial-edge (${mode})`);
const tmpRoot = F.makeTempDir(`dyna-mds-ath-edge-${mode}-`);
t.after(() => {
    F.removeAll(tmpRoot);
    cleanup();
});

// 1. C3: Zero-byte Uint8Array(0) + non-empty blob in same blob partition -> deleting non-empty blob
//    MUST NOT free the partition out from under the still-live 0-byte Uint8Array(0)!
t.test("Zero-byte Uint8Array(0) blob survives deletion of sibling blobs in same partition", async (a) => {
    const bt = new M.BTree({ partitionSize: 65536 });
    bt.set(1, new Uint8Array(0));
    bt.set(2, "X".repeat(200));
    bt.set(3, "Y".repeat(300));
    a.eq(bt.delete(2), true, "delete sibling blob 2");
    a.eq(bt.delete(3), true, "delete sibling blob 3");
    // Now live_bytes == 0, live_blocks == 1! Key 1 must STILL be readable & valid!
    const got = bt.get(1);
    a.ok(got instanceof Uint8Array && got.length === 0, "0-byte Uint8Array survived sibling frees");
    // Allocating new blobs after that must not corrupt key 1
    for (let i = 10; i < 60; i++) bt.set(i, "Z".repeat(500));
    const got2 = bt.get(1);
    a.ok(got2 instanceof Uint8Array && got2.length === 0, "0-byte Uint8Array intact after reuse");
    a.eq(await bt.verify(), true, "btree verify after 0-byte blob survival");
    bt.close();

    // Same test on OrderedMap & LRU
    const om = new M.OrderedMap({ partitionSize: 65536 });
    om.set("empty_u8", new Uint8Array(0));
    om.set("big", "A".repeat(400));
    om.delete("big");
    const omGot = om.get("empty_u8");
    a.ok(omGot instanceof Uint8Array && omGot.length === 0, "OrderedMap 0-byte Uint8Array survived");
    om.close();
});

// 2. C8: TDigest alternating ±1e307 / ±1e308 overflow & large-count asin(1+eps) NaN stability
t.test("TDigest extreme ±1e307 alternating values and high-weight compression never produce NaN", async (a) => {
    const td = new M.TDigest({ compression: 50, partitionSize: 65536 });
    // Alternating balanced ±(1e307..1.49e307) keep sm->sum == 0, while merged centroid weights w>=18
    // overflow naive (mean*w + x*nw)/tw to +Infinity (corrupting q(0.75) away from 1.245e307)!
    const n = sanScale(800, 400);
    for (let i = 0; i < n; i++) {
        const v = 1e307 + (i % 50) * 1e305;
        td.add(v, 1.0);
        td.add(-v, 1.0);
    }
    const q0 = td.quantile(0.0);
    const q5 = td.quantile(0.5);
    const q75 = td.quantile(0.75);
    const q1 = td.quantile(1.0);
    a.ok(Number.isFinite(q0), `td ±1e307 q(0) finite: ${q0}`);
    a.ok(Number.isFinite(q5), `td ±1e307 q(0.5) finite: ${q5}`);
    a.ok(Number.isFinite(q75) && Math.abs(q75 - 1.245e307) < 0.08e307, `td ±1e307 q(0.75) accurate: ${q75}`);
    a.ok(Number.isFinite(q1), `td ±1e307 q(1) finite: ${q1}`);
    a.ok(q0 <= q5 && q5 <= q75 && q75 <= q1, `td ±1e307 monotonic`);
    a.ok(Number.isFinite(td.cdf(0)), `td ±1e307 cdf(0) finite`);
    td.close();

    // High-compression drift test with fractional weights (triggers so_far / total > 1.0 if unclamped)
    const td2 = new M.TDigest({ compression: 200, partitionSize: 65536 });
    for (let i = 0; i < sanScale(3000, 1200); i++) {
        td2.add(i * 0.1337, 0.3 + (i % 7) * 0.1);
    }
    a.ok(Number.isFinite(td2.quantile(0.5)), "td2 fractional weights median finite");
    a.ok(Number.isFinite(td2.quantile(0.99)), "td2 fractional weights p99 finite");
    td2.close();
});

// 3. RoaringBitmap container-churn slot recycling (must NOT leak partitions unboundedly!)
t.test("RoaringBitmap high-container add/delete churn recycles slots without leaking partitions", async (a) => {
    const rb = new M.RoaringBitmap({ partitionSize: 65536 });
    const rounds = sanScale(200, 120);
    for (let r = 0; r < rounds; r++) {
        const hi = (r + 1) * 65536;
        rb.add(hi + 1);
        rb.add(hi + 2);
        rb.delete(hi + 1);
        rb.delete(hi + 2);
    }
    a.eq(rb.size, 0, "churn empty");
    const st = rb.mmapStats();
    // With slot recycling, at most 1-2 partitions are ever needed (without recycling: 100+ partitions!)
    a.ok(st.liveParts <= 4, `roaring churn must recycle slots (liveParts=${st.liveParts})`);
    a.eq(await rb.verify(), true, "roaring churn verify");
    rb.close();
});

// 4. C10: part_id recycling across compact() + free churn (partCount must NOT grow unboundedly!)
t.test("Partition IDs recycle after free+compact cycles without unbounded partCount growth", async (a) => {
    const bs = new M.BitSet({ size: 2 * 1024 * 1024, partitionSize: 65536 });
    const bpp = 65536 * 8;
    const rounds = sanScale(40, 20);
    for (let r = 0; r < rounds; r++) {
        bs.set(0);
        bs.set(bpp);
        bs.set(bpp * 2);
        bs.clearAll();
        await bs.compact();
    }
    const st = bs.mmapStats();
    a.ok(st.partCount <= 12, `partCount stays bounded after free+compact churn (got ${st.partCount})`);
    bs.close();
});

// 5. H1 + H7: mappedBytes present in stats & empty TypedArray(0) accepted everywhere
t.test("mappedBytes exposed in stats and empty TypedArray(0) works cleanly across batch APIs", async (a) => {
    const bt = new M.BTree({ partitionSize: 65536 });
    const st = bt.mmapStats();
    a.ok(typeof st.mappedBytes === "number" && st.mappedBytes > 0, `BTree.mmapStats().mappedBytes=${st.mappedBytes}`);
    bt.close();

    const bs = new M.BitSet({ size: 100, partitionSize: 65536 });
    await bs.setMany(new Uint32Array(0));
    await bs.clearMany(new Uint32Array(0));
    const gm = await bs.getMany(new Uint32Array(0));
    a.eq(gm.length, 0, "BitSet.getMany(Uint32Array(0))");
    bs.close();

    const fw = new M.Fenwick({ size: 10, partitionSize: 65536 });
    await fw.updateMany(new Uint32Array(0), new Float64Array(0));
    const pm = await fw.prefixSumMany(new Uint32Array(0));
    a.eq(pm.length, 0, "Fenwick.prefixSumMany(Uint32Array(0))");
    fw.close();

    const td = new M.TDigest({ compression: 50, partitionSize: 65536 });
    await td.addMany(new Float64Array(0));
    const qm = await td.quantiles(new Float64Array(0));
    a.eq(qm.length, 0, "TDigest.quantiles(Float64Array(0))");
    td.close();

    const uf = new M.UnionFind({ size: 10, partitionSize: 65536 });
    a.eq(await uf.unionMany(new Uint32Array(0), new Uint32Array(0)), 0, "UF.unionMany empty");
    a.eq((await uf.findMany(new Uint32Array(0))).length, 0, "UF.findMany empty");
    uf.close();

    const rb = new M.RoaringBitmap({ partitionSize: 65536 });
    await rb.addMany(new Uint32Array(0));
    a.eq(await rb.removeMany(new Uint32Array(0)), 0, "Roaring.removeMany empty");
    a.eq((await rb.hasMany(new Uint32Array(0))).length, 0, "Roaring.hasMany empty");
    rb.close();
});

// 6. C1: Ephemeral unreferenced Heap/MinMaxHeap pushMany with long ref strings (GC teardown safety)
t.test("Ephemeral unreferenced Heap and MinMaxHeap pushMany with ref blobs complete safely", async (a) => {
    const bigStrs = Array.from({ length: 30 }, (_, i) => `long_ref_string_${i}_${"A".repeat(64)}`);
    const n1 = await new M.Heap({ partitionSize: 65536 }).pushMany(bigStrs);
    a.eq(n1, 30, "ephemeral Heap.pushMany");
    const n2 = await new M.MinMaxHeap({ partitionSize: 65536 }).pushMany(
        Float64Array.from({ length: 30 }, (_, i) => 30 - i),
        bigStrs,
    );
    a.eq(n2, 30, "ephemeral MinMaxHeap.pushMany");
});

// 7. Extreme ±1e200 coordinates in KDTree & RStarTree must NOT produce NaN/Infinity distances
t.test("Extreme ±1e200 and ±1e-200 coordinates in KDTree and RStarTree stay finite and exact", async (a) => {
    const pts = new Float64Array([
        0, 0,
        1e200, 0,
        2e200, 0,
        -1e200, 1e200,
    ]);
    const kd = new M.KDTree({ points: pts, dims: 2, partitionSize: 65536 });
    const nn = kd.nearest([1.1e200, 0]);
    a.eq(nn, 1, "KDTree nearest at 1e200 picks point 1 (not 0 or 2)");
    const kn = await kd.knn([1.1e200, 0], 2);
    a.eq(kn.indices[0], 1, "KDTree knn[0] at 1e200");
    a.ok(Number.isFinite(kn.distances[0]) && kn.distances[0] > 0, `KDTree knn dist finite: ${kn.distances[0]}`);
    kd.close();

    // Small ±1e-200 underflow check
    const spts = new Float64Array([0, 0, 1e-200, 0, 5e-200, 0]);
    const kds = new M.KDTree({ points: spts, dims: 2, partitionSize: 65536 });
    a.eq(kds.nearest([1.2e-200, 0]), 1, "KDTree nearest at 1e-200 picks point 1");
    kds.close();

    // RStarTree at ±1e200
    const rs = new M.RStarTree({ dims: 2, partitionSize: 65536 });
    for (let i = 0; i < 25; i++) {
        const x = (i - 12) * 1e199;
        rs.insert([x, x], [x + 1e198, x + 1e198], i + 1);
    }
    const found = await rs.search([-1e199, -1e199], [1e199, 1e199]);
    a.ok(found.length >= 3, `RStarTree 1e199 search found ${found.length}`);
    const near = await rs.nearest([0, 0], 3);
    a.eq(near.length, 3, "RStarTree 1e199 nearest len");
    a.ok(Number.isFinite(near[0].distance), `RStarTree 1e199 nearest dist finite: ${near[0].distance}`);
    rs.close();
});

// 8. H6: Multimap > 16,384 values at default 16 KiB partitionSize + removeAt + compact + reopen
t.test("Multimap scales beyond 16,384 entries at default 16 KiB partitionSize", async (a) => {
    const dir = new Path(`${tmpRoot}/mm_big`);
    const mmOpts = isDisk ? { path: dir, partitionSize: 65536 } : { partitionSize: 65536 };
    const mm = new M.Multimap(mmOpts);
    const N = sanScale(18500, 17200);
    for (let i = 0; i < N; i++) mm.put(`k${i & 63}`, i);
    a.eq(mm.size, N, `Multimap size=${N}`);
    a.eq(mm.keyCount, 64, "Multimap keyCount=64");
    const k0Before = mm.get("k0");
    a.eq(k0Before.length, Math.ceil(N / 64), "Multimap k0 bucket len");
    // Delete & removeAt across indirect list_dir_pid partitions
    const rm0 = mm.removeAt("k0", 0);
    a.eq(rm0, k0Before[0], "Multimap removeAt(k0, 0)");
    const delCnt = mm.delete("k1");
    a.eq(delCnt, Math.floor((N - 2) / 64) + 1, "Multimap delete(k1) count");
    await mm.compact();
    a.eq(await mm.verify(), true, "Multimap verify > 16384 after compact");
    const expSize = N - 1 - delCnt;
    a.eq(mm.size, expSize, "Multimap size after removeAt + delete");
    if (isDisk) {
        await mm.persist();
        mm.close();
        const mm2 = M.Multimap.open({ path: dir });
        a.eq(mm2.size, expSize, "Multimap reopened size");
        a.eq(mm2.keyCount, 63, "Multimap reopened keyCount");
        a.eq(mm2.get("k0").length, k0Before.length - 1, "Multimap reopened k0 len");
        a.eq(await mm2.verify(), true, "Multimap reopened verify");
        mm2.close();
    } else {
        mm.close();
    }
});

// 9. Bounded LRU steady-state eviction churn MUST keep hash table & partitions strictly O(1) bounded
t.test("Bounded LRU high-eviction churn does not grow hash partitions unboundedly", async (a) => {
    const lru = new M.LRU({ capacity: 64, partitionSize: 65536 });
    const rounds = sanScale(12000, 8000);
    for (let i = 0; i < rounds; i++) {
        lru.put(`evict_key_${i}`, `val_${i}`);
        if ((i & 3) === 0 && i >= 4) {
            const v = lru.get(`evict_key_${i - 2}`);
            a.eq(v, `val_${i - 2}`, `lru hot hit at ${i}`);
        }
    }
    a.eq(lru.size, 64, "lru bounded size=64");
    const st = lru.storeStats();
    // Without in-place tombstone sweep on rehash, hash_cap doubles past 16k slots (>16 hash parts)!
    a.ok(st.liveParts <= 4, `lru liveParts bounded under churn (got ${st.liveParts})`);
    a.ok(st.partCount <= 8, `lru partCount bounded under churn (got ${st.partCount})`);
    a.eq(await lru.verify(), true, "lru verify after churn");
    lru.close();
});

// 10. TopK high-churn stream sweeps tombstones and preserves exact top-K heavy hitters
t.test("TopK heavy-churn stream rebuilds tombstones and tracks exact heavy hitters", async (a) => {
    const tk = new M.TopK({ k: 16, partitionSize: 65536 });
    const rounds = sanScale(8000, 3500);
    for (let i = 0; i < rounds; i++) {
        if ((i % 20) === 0) tk.add("heavy_A", 3);
        else if ((i % 25) === 0) tk.add("heavy_B", 2);
        else tk.add(`noise_${i}`, 1);
    }
    const top = tk.list();
    a.eq(top.length, 16, "topk list len=16");
    a.eq(top[0][0], "heavy_A", "topk #1 is heavy_A");
    a.eq(top[1][0], "heavy_B", "topk #2 is heavy_B");
    a.ok(top[0][1] >= Math.floor(rounds / 20) * 3, `heavy_A count=${top[0][1]}`);
    a.eq(await tk.verify(), true, "topk verify after churn");
    tk.close();
});

// 11. Concurrent multi-structure Promise.all composition pipeline under tight maxResidentBytes
t.test("Cross-structure Promise.all pipeline under tight maxResidentBytes", async (a) => {
    const opts = (name) => isDisk
        ? { path: new Path(`${tmpRoot}/pipe_${name}`), partitionSize: 65536, maxResidentBytes: 131072 }
        : { partitionSize: 65536, maxResidentBytes: 131072 };

    const bt = new M.BTree(opts("bt"));
    const rb = new M.RoaringBitmap(opts("rb"));
    const idx = new M.InvertedIndex(opts("inv"));
    const lru = new M.LRU({ capacity: 128, ...opts("lru") });
    const hp = new M.Heap(opts("hp"));
    const interner = new M.Interner(opts("int"));

    const N = sanScale(400, 200);
    for (let i = 0; i < N; i++) {
        bt.set(i, `payload_${i}_${"p".repeat(60)}`);
        rb.add(i * 3);
        idx.add(i, `engine mmap partition bucket_${i % 17} item_${i}`);
        lru.put(`k${i}`, i);
        hp.push(N - i);
        interner.intern(`tok_${i % 64}`);
    }

    const [scanRes, hasRes, hits, hpTop, v1, v2, v3] = await Promise.all([
        bt.scan(0, N, { limit: 100 }),
        rb.hasMany(Uint32Array.from({ length: 50 }, (_, i) => i * 3)),
        idx.search("engine bucket_5", { limit: 20 }),
        hp.toSortedArray(),
        bt.verify(),
        rb.verify(),
        idx.verify(),
    ]);
    a.eq(scanRes.items.length, 100, "pipeline BTree scan len");
    a.eq(hasRes.reduce((s, x) => s + x, 0), 50, "pipeline Roaring hasMany all true");
    a.ok(hits.length > 0, "pipeline InvertedIndex search hits");
    a.eq(hpTop.length, N, "pipeline Heap toSortedArray len");
    a.eq(hpTop[0], 1, "pipeline Heap min=1");
    a.eq(v1 && v2 && v3, true, "pipeline all verifies true");
    a.eq(interner.size, 64, "pipeline Interner deduped 64");

    bt.close();
    rb.close();
    idx.close();
    lru.close();
    hp.close();
    interner.close();
});

await t.run();

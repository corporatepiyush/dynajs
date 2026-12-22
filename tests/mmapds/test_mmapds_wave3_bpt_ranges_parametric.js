// covers: contract dyna:mmapds.* -- Wave 3 standalone numeric B+Tree, XArray, RangeMap, IntervalTree, RangeSet, TDigest
// Tests: 64K..64M partition matrix & demand-paging RSS, SoA 4 KiB leaves (KV/SET/INTERVAL/XARRAY),
// 192-bit XArray mark bitmaps across 63/64 & 127/128 word boundaries & splits/deletes/compacts,
// RangeMap & RangeSet differential oracles, IntervalTree prefix_max_hi long-span + progressive SoA growth,
// TDigest 64B dpart headers & compact(), P8 compact() disk & leaf-merge reclamation, readOnly, P10 corruption.
import { suite } from "../lib/kit.js";
import * as rawMmapds from "dyna:mmapds";
import * as F from "dyna:file";
import { initMmapdsMode } from "./mode_helper.js";
import { sanScale, makeStorageRng } from "../lib/storage_param_kit.js";

const { Path } = F;
const { mmapds: M, mode, cleanup } = await initMmapdsMode(rawMmapds, "wave3_bpt_ranges");
const t = suite(`mmapds-wave3-bpt-ranges-parametric (${mode})`);
const tmpRoot = F.makeTempDir(`dyna-w3-bpt-${mode}-`);
let seq = 0;
const mkDir = (tag) => new Path(`${tmpRoot}/${tag}_${seq++}`);

t.after(() => {
    F.removeAll(tmpRoot);
    cleanup();
});

// 1. Partition matrix (64K/16K..64M/16M) + 64 MiB OS demand-paging RSS + reopen across all Wave 3 structures
t.test("1. Partition matrix (64K/16K..64M/16M) + 64 MiB demand-paging RSS + reopen across Wave 3", async (a) => {
    const configs = [
        [65536, 16384],
        [262144, 65536],
        [67108864, 16777216],
    ];
    for (const [ps, mps] of configs) {
        // BTree
        const dBt = mkDir(`bt_${ps}`);
        const bt = new rawMmapds.BTree({ path: dBt, partitionSize: ps, metaPartitionSize: mps });
        for (let i = 0; i < 200; i++) bt.set(i * 3, `v_${ps}_${i}`);
        await bt.persist({ full: false });
        const bst = bt.mmapStats();
        a.eq(bst.partitionSize, ps, `BTree ps=${ps}`);
        a.eq(bst.metaPartitionSize, mps, `BTree mps=${mps}`);
        if (ps === 67108864) a.ok(bst.residentBytes < 16 * 1024 * 1024, `BTree 64M RSS=${bst.residentBytes}`);
        a.eq(await bt.verify(), true, `BTree verify ps=${ps}`);
        bt.close();
        const btRo = rawMmapds.BTree.open({ path: dBt, readOnly: true });
        a.eq(btRo.size, 200);
        a.eq(btRo.get(300), `v_${ps}_100`);
        a.eq(btRo.get(301), undefined);
        a.eq(btRo.rank(300), 100);
        a.eq(btRo.at(100)[0], 300);
        btRo.close();

        // XArray
        const dXa = mkDir(`xa_${ps}`);
        const xa = new rawMmapds.XArray({ path: dXa, partitionSize: ps, metaPartitionSize: mps });
        for (let i = 0; i < 200; i++) {
            xa.set(i * 5, i * 10);
            if (i % 25 === 0) xa.mark(i * 5, 2, true);
        }
        await xa.persist({ full: false });
        if (ps === 67108864) a.ok(xa.mmapStats().residentBytes < 16 * 1024 * 1024, `XArray 64M RSS`);
        a.eq(await xa.verify(), true);
        xa.close();
        const xaRo = rawMmapds.XArray.open({ path: dXa, readOnly: true });
        a.eq(xaRo.size, 200);
        a.eq(xaRo.isMarked(125, 2), true);
        a.eq(xaRo.isMarked(120, 2), false);
        a.eq(xaRo.nextMarked(2, 126)[0], 250);
        xaRo.close();

        // IntervalTree
        const dIv = mkDir(`iv_${ps}`);
        const iv = new rawMmapds.IntervalTree({ path: dIv, partitionSize: ps, metaPartitionSize: mps });
        for (let i = 0; i < 200; i++) iv.insert(i * 10, i * 10 + 5, `iv_${i}`);
        await iv.persist({ full: false });
        if (ps === 67108864) a.ok(iv.stats().residentBytes < 16 * 1024 * 1024, `IntervalTree 64M RSS`);
        a.eq(await iv.verify(), true);
        iv.close();
        const ivRo = rawMmapds.IntervalTree.open({ path: dIv, readOnly: true });
        a.eq(ivRo.size, 200);
        const hits = await ivRo.overlapping(502, 504);
        a.eq(hits.length, 1);
        a.eq(hits[0][2], "iv_50");
        ivRo.close();

        // TDigest
        const dTd = mkDir(`td_${ps}`);
        const td = new rawMmapds.TDigest({ path: dTd, compression: 100, partitionSize: ps, metaPartitionSize: mps });
        for (let i = 0; i < 500; i++) td.add(i);
        await td.compact();
        await td.persist({ full: false });
        if (ps === 67108864) a.ok(td.mmapStats().residentBytes < 16 * 1024 * 1024, `TDigest 64M RSS`);
        a.eq(await td.verify(), true);
        td.close();
        const tdRo = rawMmapds.TDigest.open({ path: dTd, readOnly: true });
        const q50 = tdRo.quantile(0.5);
        a.ok(q50 >= 235 && q50 <= 265, `TDigest p50=${q50}`);
        tdRo.close();
    }
    // Verify RStarTree({ dims: 1 }) persists and reopens cleanly
    const dRs1 = mkDir("rstar_1d");
    const rs1 = new rawMmapds.RStarTree({ path: dRs1, dims: 1, partitionSize: 65536, metaPartitionSize: 16384 });
    rs1.insert([10], [20], 7);
    await rs1.persist({ full: false });
    rs1.close();
    const rs1Ro = rawMmapds.RStarTree.open({ path: dRs1, readOnly: true });
    a.eq((await rs1Ro.search([15], [16])).length, 1);
    rs1Ro.close();
});

// 2. BTree + SortedSet + SortedMap + numeric RBTree/WBTree/SkipList differential oracle & P8 compact()
t.test("2. Numeric BTree/SortedSet/SortedMap/WBTree oracle, Bloom skip, order stats & P8 compact() reclamation", async (a) => {
    const N = sanScale(12000, 5000);
    const rng = makeStorageRng(0x30301);
    const val128 = "B".repeat(120);

    // 2a. BTree with 128B blob values -> split, hit/miss, rank/at, scan cursor, 50% delete + compact()
    const dBt = mkDir("bt_compact");
    const bt = new rawMmapds.BTree({ path: dBt, partitionSize: 65536, metaPartitionSize: 16384 });
    const oracle = new Map();
    const specials = [-Infinity, -1e300, -1, 0, 1e-300, 1, 1e300, Infinity];
    for (let i = 0; i < specials.length; i++) {
        bt.set(specials[i], `sp_${i}`);
        oracle.set(specials[i], `sp_${i}`);
    }
    for (let i = 0; i < N; i++) {
        const k = i * 2 + 10;
        const v = val128 + String(i).padStart(8, "0");
        bt.set(k, v);
        oracle.set(k, v);
    }
    // Overwrite same value (store-elision path) + new value (blob release path)
    bt.set(10, val128 + "00000000");
    bt.set(12, "short_inline");
    oracle.set(12, "short_inline");

    await bt.persist({ full: false });
    const stBefore = bt.mmapStats();
    a.ok(stBefore.liveParts >= 5, `BTree spread across ${stBefore.liveParts} partitions`);

    // Verify hits, Bloom misses, rank, at, paginated scan
    const sortedKeys = [...oracle.keys()].sort((x, y) => x - y);
    a.eq(bt.size, sortedKeys.length);
    a.eq(bt.first()[0], -Infinity);
    a.eq(bt.last()[0], Infinity);
    for (let q = 0; q < 200; q++) {
        const idx = rng.int(0, sortedKeys.length - 1);
        const k = sortedKeys[idx];
        a.eq(bt.get(k), oracle.get(k), `BTree get(${idx})`);
        a.eq(bt.rank(k), idx, `BTree rank(${idx})`);
        a.eq(bt.at(idx)[0], k, `BTree at(${idx})`);
        if (k > 10 && k < 10 + N * 2) a.eq(bt.get(k + 1), undefined, `BTree Bloom miss(${idx})`);
    }
    const page1 = await bt.scan(100, 200, { limit: 7 });
    a.eq(page1.items.length, 7);
    a.eq(page1.done, false);
    const page2 = await bt.scan(100, 200, { after: page1.nextCursor, limit: 7 });
    a.eq(page2.items.length, 7);
    a.eq(page2.items[0][0], page1.nextCursor + 2);

    // Delete 50% interleaved + compact() -> MUST reclaim >28% disk & merge partitions!
    for (let i = 0; i < N; i += 2) {
        a.eq(bt.delete(i * 2 + 10), true);
        oracle.delete(i * 2 + 10);
    }
    await bt.compact();
    await bt.persist({ full: false });
    const stAfter = bt.mmapStats();
    a.ok(stAfter.diskBytes < stBefore.diskBytes * 0.72,
        `BTree compact() must reclaim >28% disk: before=${stBefore.diskBytes}, after=${stAfter.diskBytes}`);
    a.ok(stAfter.liveParts < stBefore.liveParts,
        `BTree compact() merged parts: before=${stBefore.liveParts}, after=${stAfter.liveParts}`);
    a.eq(bt.size, oracle.size);
    for (let i = 0; i < N; i += 29) {
        const k = i * 2 + 10;
        a.eq(bt.get(k), i % 2 === 1 ? oracle.get(k) : undefined, `BTree post-compact get(${i})`);
    }
    a.eq(await bt.verify(), true);
    bt.close();

    // 2b. Pure inline-value BTree (0 blobs): 50% delete + compact() MUST merge sparse partitions!
    const dBtLeaf = mkDir("bt_leaf_merge");
    const btL = new rawMmapds.BTree({ path: dBtLeaf, partitionSize: 65536, metaPartitionSize: 16384 });
    const nL = sanScale(14000, 7000);
    for (let i = 0; i < nL; i++) btL.set(i * 2, i);
    const btLBefore = btL.mmapStats().liveParts;
    a.ok(btLBefore >= 4, `inline BTree spans >=4 parts (got ${btLBefore})`);
    for (let i = 0; i < nL; i += 2) btL.delete(i * 2);
    await btL.compact();
    const btLAfter = btL.mmapStats().liveParts;
    a.ok(btLAfter <= Math.ceil(btLBefore * 0.65),
        `inline BTree compact() MUST merge partitions: before=${btLBefore}, after=${btLAfter}`);
    a.eq(btL.size, Math.floor(nL / 2));
    a.eq(btL.get(202), 101);
    a.eq(btL.get(200), undefined);
    a.eq(await btL.verify(), true);
    btL.close();

    // 2c. SortedSet (MDS_BPT_SET: 504 keys/leaf): 50% delete + compact() merges partitions!
    const dSs = mkDir("ss_compact");
    const ss = new rawMmapds.SortedSet({ path: dSs, partitionSize: 65536, metaPartitionSize: 16384 });
    const nSs = sanScale(32000, 26000);
    for (let i = 0; i < nSs; i++) ss.add(i * 2);
    const ssBefore = ss.stats().liveParts;
    a.ok(ssBefore >= 4, `SortedSet spans >=4 parts (got ${ssBefore})`);
    for (let i = 0; i < nSs; i += 2) ss.delete(i * 2);
    await ss.compact();
    await ss.persist({ full: false });
    const ssAfter = ss.stats().liveParts;
    a.ok(ssAfter <= Math.ceil(ssBefore * 0.65),
        `SortedSet compact() MUST merge parts: before=${ssBefore}, after=${ssAfter}`);
    a.eq(ss.size, Math.floor(nSs / 2));
    a.eq(ss.has(202), true);
    a.eq(ss.has(200), false);
    a.eq(ss.floor(203), 202);
    a.eq(ss.ceil(201), 202);
    a.eq(await ss.verify(), true);
    ss.close();

    // 2d. Numeric WBTree/RBTree/SkipList wrappers
    for (const [name, Cls] of [["WBTree", rawMmapds.WBTree], ["RBTree", rawMmapds.RBTree], ["SkipList", rawMmapds.SkipList]]) {
        const d = mkDir(`num_${name}`);
        const tr = new Cls({ path: d, partitionSize: 65536, metaPartitionSize: 16384 });
        const n = sanScale(4000, 2000);
        for (let i = 0; i < n; i++) tr.set(i * 2, i * 10);
        a.eq(tr.size, n, `${name} size`);
        a.eq(tr.floorKey(201), 200, `${name} floorKey`);
        a.eq(tr.ceilKey(201), 202, `${name} ceilKey`);
        a.eq(tr.firstKey(), 0, `${name} firstKey`);
        a.eq(tr.lastKey(), (n - 1) * 2, `${name} lastKey`);
        for (let i = 0; i < n; i += 2) tr.delete(i * 2);
        await tr.compact();
        await tr.persist({ full: false });
        a.eq(await tr.verify(), true, `${name} verify`);
        tr.close();
        const ro = Cls.open({ path: d, readOnly: true });
        a.eq(ro.size, Math.floor(n / 2), `${name} reopen size`);
        a.eq(ro.get(202), 1010, `${name} reopen hit`);
        a.eq(ro.get(200), undefined, `${name} reopen miss`);
        ro.close();
    }
});

// 3. XArray 192-bit mark bitmaps across word boundaries (63/64, 127/128), splits, deletes, BigInt, sparse mark-skip & compact
t.test("3. XArray 192-bit mark bitmaps (word 63/64/127/128 edges), splits, deletes, BigInt, sparse mark-skip & compact", async (a) => {
    const dXa = mkDir("xa_full");
    const xa = new rawMmapds.XArray({ path: dXa, partitionSize: 65536, metaPartitionSize: 16384 });
    const oracleVal = new Map();
    const oracleMarks = [new Set(), new Set(), new Set()];
    const rng = makeStorageRng(0x30303);

    // Step 1: Stress a single leaf right around word boundaries 63/64, 127/128, and leaf split boundary 164!
    for (let i = 0; i < 400; i++) {
        const idx = i * 2;
        xa.set(idx, `v_${idx}`);
        oracleVal.set(idx, `v_${idx}`);
        if (i === 0 || i === 62 || i === 63 || i === 64 || i === 65 || i === 126 || i === 127 || i === 128 || i === 163 || i === 164 || i % 17 === 0) {
            xa.mark(idx, 0, true); oracleMarks[0].add(idx);
        }
        if (i % 23 === 0) { xa.mark(idx, 1, true); oracleMarks[1].add(idx); }
        if (i % 31 === 0) { xa.mark(idx, 2, true); oracleMarks[2].add(idx); }
    }
    // Insert odd keys in the middle (forces bm192_insert shifts across word boundaries 63->64 and 127->128!)
    for (let i = 0; i < 200; i++) {
        const idx = i * 2 + 1;
        xa.set(idx, `odd_${idx}`);
        oracleVal.set(idx, `odd_${idx}`);
    }
    // Overwrite marked keys -> marks MUST be preserved!
    xa.set(126, "overwritten_126");
    oracleVal.set(126, "overwritten_126");
    a.eq(xa.isMarked(126, 0), true, "XArray.set preserves mark 0 on overwrite");

    // Delete keys before word boundaries (forces bm192_delete shifts across 64->63 and 128->127!)
    for (let i = 0; i < 200; i += 3) {
        const idx = i * 2 + 1;
        a.eq(xa.delete(idx), true);
        oracleVal.delete(idx);
    }
    // Toggle marks off & verify
    for (const m of [0, 1, 2]) {
        const got = Array.from(await xa.findMarked(m, 0, 10000, 10000));
        const want = [...oracleMarks[m]].sort((x, y) => x - y);
        a.eq(got.length, want.length, `XArray mark ${m} count after shift/split/delete`);
        for (let i = 0; i < want.length; i++) a.eq(got[i], want[i], `XArray mark ${m}[${i}]`);
    }

    // Step 2: Expand to multi-partition (10,000 entries), mark ONLY 5 far-end indices with mark 1, test O(1) partition skip!
    const nXa = sanScale(10000, 5000);
    for (let i = 1000; i < 1000 + nXa; i++) {
        xa.set(i * 10, `big_${i}`);
    }
    const farMarks = [1000 + nXa - 50, 1000 + nXa - 30, 1000 + nXa - 10].map((x) => x * 10);
    for (const k of farMarks) {
        xa.mark(k, 1, true);
        oracleMarks[1].add(k);
    }
    // Also test uint64 BigInt extreme index 2^64 - 1n
    const maxU64 = (1n << 64n) - 1n;
    xa.set(maxU64, "u64_max");
    xa.mark(maxU64, 2, true);
    a.eq(xa.get(maxU64), "u64_max");
    a.eq(xa.isMarked(maxU64, 2), true);
    const nmFar = xa.nextMarked(1, 5000);
    a.eq(nmFar[0], farMarks[0], "nextMarked skips unmarked partitions to exact far mark");
    const nmMax = xa.nextMarked(2, 1n << 60n);
    a.eq(nmMax[0], maxU64, "nextMarked finds uint64 max BigInt mark");

    // Step 3: Delete 50% of multi-part entries + compact() -> merges partitions AND preserves ALL marks!
    const partsBefore = xa.mmapStats().liveParts;
    a.ok(partsBefore >= 3, `XArray spans >=3 parts (got ${partsBefore})`);
    for (let i = 1000; i < 1000 + nXa; i += 2) {
        const k = i * 10;
        if (!farMarks.includes(k)) xa.delete(k);
    }
    await xa.compact();
    await xa.persist({ full: false });
    const partsAfter = xa.mmapStats().liveParts;
    a.ok(partsAfter < partsBefore, `XArray compact() merged parts: before=${partsBefore}, after=${partsAfter}`);
    a.eq(xa.nextMarked(1, 5000)[0], farMarks[0], "mark 1 preserved after compact()");
    a.eq(xa.isMarked(maxU64, 2), true, "BigInt max mark preserved after compact()");
    a.eq(await xa.verify(), true);
    xa.close();

    // Reopen and verify all marks persisted in idx.mds aux_agg & leaves
    const xaRo = rawMmapds.XArray.open({ path: dXa, readOnly: true });
    a.eq(xaRo.nextMarked(1, 5000)[0], farMarks[0]);
    a.eq(xaRo.isMarked(maxU64, 2), true);
    const fm = Array.from(await xaRo.findMarked(1, 5000, (1000 + nXa) * 10, 100));
    a.eq(fm.length, farMarks.length);
    for (let i = 0; i < farMarks.length; i++) a.eq(fm[i], farMarks[i]);
    xaRo.close();
});

// 4. RangeMap (MDS_BPT_INTERVAL) & RangeSet differential oracles + blob split independence + compact()
t.test("4. RangeMap & RangeSet differential oracles, -0/+0, blob split independence & compact() reclamation", async (a) => {
    const dRm = mkDir("rm_oracle");
    const rm = new rawMmapds.RangeMap({ path: dRm, partitionSize: 65536, metaPartitionSize: 16384 });
    const bigVal = { payload: "R".repeat(3000), tag: "split-me" };

    // Split a single blob-valued interval into 2 independent halves, delete left -> right stays intact!
    rm.put(-10, 100, bigVal);
    rm.remove(20, 40);
    a.eq(rm.size, 2);
    a.eq(rm.get(-0.0).tag, "split-me", "-0.0 hits [-10, 20)");
    a.eq(rm.get(25), undefined, "gap [20, 40) is empty");
    a.eq(rm.get(50).tag, "split-me", "right half [40, 100) intact");
    rm.remove(-10, 20);
    a.eq(rm.get(50).payload.length, 3000, "right half blob survives left half deletion");

    // Scale up to multi-partition RangeMap, check entries() O(N) scan & compact() reclamation
    rm.clear();
    const nRm = sanScale(6000, 3000);
    const v200 = "M".repeat(200);
    for (let i = 0; i < nRm; i++) rm.put(i * 10, i * 10 + 7, v200 + i);
    await rm.persist({ full: false });
    const rmBefore = rm.stats();
    const allRm = rm.entries();
    a.eq(allRm.length, nRm, "RangeMap entries count");
    a.eq(allRm[500][0], 5000);
    a.eq(allRm[500][1], 5007);
    a.eq(allRm[500][2], v200 + 500);
    for (let i = 0; i < nRm; i += 2) rm.remove(i * 10, i * 10 + 7);
    await rm.compact();
    await rm.persist({ full: false });
    const rmAfter = rm.stats();
    a.ok(rmAfter.diskBytes < rmBefore.diskBytes * 0.72,
        `RangeMap compact() reclaims >28% disk: before=${rmBefore.diskBytes}, after=${rmAfter.diskBytes}`);
    a.eq(rm.get(5013), v200 + 501);
    a.eq(rm.get(5003), undefined);
    a.eq(await rm.verify(), true);
    rm.close();

    // RangeSet multi-part add/merge/remove/complement/measure/compact
    const dRs = mkDir("rs_oracle");
    const rs = new rawMmapds.RangeSet({ path: dRs, partitionSize: 65536, metaPartitionSize: 16384 });
    const nRs = sanScale(8000, 4000);
    for (let i = 0; i < nRs; i++) rs.add(i * 10, i * 10 + 6);
    a.eq(rs.size, nRs);
    a.eq(rs.measure, nRs * 6);
    a.eq(rs.contains(5003), true);
    a.eq(rs.contains(5007), false);
    a.eq(rs.encloses(5001, 5005), true);
    a.eq(rs.intersects(5005, 5012), true);
    const comp = await rs.complement(0, 25);
    a.eq(comp.length, 2);
    a.eq(comp[0][0], 6); a.eq(comp[0][1], 10);
    a.eq(comp[1][0], 16); a.eq(comp[1][1], 20);
    const rsBefore = rs.mmapStats().liveParts;
    for (let i = 0; i < nRs; i += 2) rs.remove(i * 10, i * 10 + 6);
    await rs.compact();
    await rs.persist({ full: false });
    a.ok(rs.mmapStats().liveParts < rsBefore, `RangeSet compact() merged parts`);
    a.eq(await rs.verify(), true);
    rs.close();
});

// 5. IntervalTree augmented prefix_max_hi (long spanning interval in part 0 + 15 partitions), -0/+0, 256K SoA growth & compact
t.test("5. IntervalTree prefix_max_hi long-span + -0/+0 + 256K progressive SoA growth & compact()", async (a) => {
    const dIv = mkDir("iv_full");
    const iv = new rawMmapds.IntervalTree({ path: dIv, partitionSize: 65536, metaPartitionSize: 16384 });

    // Bury a giant spanning interval in partition 0 alongside 12,000 short intervals across >=6 partitions!
    iv.insert(-10, 1e9, "GIANT_SPAN");
    iv.insert(-0.0, 0.0, "ZERO_POINT");
    const nIv = sanScale(12000, 5000);
    for (let i = 0; i < nIv; i++) {
        const lo = i * 20 + 1;
        iv.insert(lo, lo + 10, `iv_${i}`);
    }
    // Duplicate interval
    iv.insert(5001, 5011, "DUP_5001");

    await iv.persist({ full: false });
    a.ok(iv.stats().liveParts >= 3, `IntervalTree spans >=3 parts (got ${iv.stats().liveParts})`);

    // Late stabbing query MUST return BOTH GIANT_SPAN (from part 0!) AND the matching late interval!
    const lateLo = (nIv - 10) * 20 + 1;
    const lateHits = await iv.overlapping(lateLo + 2, lateLo + 5);
    const lateTags = lateHits.map((x) => x[2]).sort();
    a.eq(lateTags.length, 2, "late stab finds GIANT_SPAN + local interval");
    a.eq(lateTags[0], "GIANT_SPAN");
    a.eq(lateTags[1], `iv_${nIv - 10}`);

    // Duplicate check
    const dupHits = await iv.at(5005);
    a.eq(dupHits.length, 3, "at(5005) finds GIANT_SPAN + iv_250 + DUP_5001");

    // -0.0 / +0.0 stabbing equality
    const zHits = await iv.overlapping(-0.0, -0.0);
    a.eq(zHits.length, 2, "overlapping(-0.0, -0.0) finds GIANT_SPAN + ZERO_POINT");

    // Progressive SoA 256 KiB growth (64K -> 128K -> 256K) + reopen
    const dIvBig = mkDir("iv_256k");
    const ivBig = new rawMmapds.IntervalTree({ path: dIvBig, partitionSize: 262144, metaPartitionSize: 16384 });
    const nBig = sanScale(5000, 2600);
    for (let i = 0; i < nBig; i++) ivBig.insert(i * 5, i * 5 + 3, i);
    await ivBig.compact();
    await ivBig.persist({ full: false });
    a.eq(await ivBig.verify(), true);
    ivBig.close();
    const ivBigRo = rawMmapds.IntervalTree.open({ path: dIvBig, readOnly: true });
    a.eq(ivBigRo.size, nBig);
    a.eq((await ivBigRo.at(12501))[0][2], 2500);
    ivBigRo.close();

    iv.close();
});

// 6. readOnly enforcement, strict scan options, drain-to-0 & P10 corruption fail-closed across Wave 3
t.test("6. readOnly enforcement, strict options, drain-to-0 & P10 idx.mds/slab corruption fail-closed", async (a) => {
    // 6a. Drain-to-0 multi-part BTree + readOnly checks + strict scan options
    const dBt = mkDir("bt_ro");
    const bt = new rawMmapds.BTree({ path: dBt, partitionSize: 65536, metaPartitionSize: 16384 });
    const nDr = sanScale(6000, 3000);
    for (let i = 0; i < nDr; i++) bt.set(i, i);
    await bt.persist({ full: false });
    for (let i = 0; i < nDr - 1; i++) bt.delete(i);
    await bt.persist({ full: false });
    a.eq(bt.delete(nDr - 1), true);
    a.eq(bt.size, 0);
    await bt.persist({ full: true });
    a.eq(await bt.verify(), true);
    bt.close();

    const btRo = rawMmapds.BTree.open({ path: dBt, readOnly: true });
    a.eq(btRo.size, 0);
    a.throws(() => btRo.set(1, 1), /read-?only/i, "readOnly BTree.set");
    a.throws(() => btRo.delete(1), /read-?only/i, "readOnly BTree.delete");
    a.throws(() => btRo.clear(), /read-?only/i, "readOnly BTree.clear");
    let rej = false;
    try { await btRo.scan(0, 10, { bogus: 1 }); } catch { rej = true; }
    a.eq(rej, true, "BTree.scan rejects unknown option key");
    rej = false;
    try { await btRo.scan(0, 10, null); } catch { rej = true; }
    a.eq(rej, true, "BTree.scan rejects null options");
    btRo.close();

    // 6b. P10 corruption on BTree, XArray, IntervalTree, TDigest
    for (const [name, setup] of [
        ["BTree", async (d) => {
            const x = new rawMmapds.BTree({ path: d, partitionSize: 65536, metaPartitionSize: 16384 });
            for (let i = 0; i < 100; i++) x.set(i, `v_${i}`);
            await x.persist({ full: true }); x.close();
            return () => rawMmapds.BTree.open({ path: d, readOnly: true });
        }],
        ["XArray", async (d) => {
            const x = new rawMmapds.XArray({ path: d, partitionSize: 65536, metaPartitionSize: 16384 });
            for (let i = 0; i < 100; i++) { x.set(i, i); x.mark(i, 0, true); }
            await x.persist({ full: true }); x.close();
            return () => rawMmapds.XArray.open({ path: d, readOnly: true });
        }],
        ["IntervalTree", async (d) => {
            const x = new rawMmapds.IntervalTree({ path: d, partitionSize: 65536, metaPartitionSize: 16384 });
            for (let i = 0; i < 100; i++) x.insert(i, i + 5, i);
            await x.persist({ full: true }); x.close();
            return () => rawMmapds.IntervalTree.open({ path: d, readOnly: true });
        }],
        ["TDigest", async (d) => {
            const x = new rawMmapds.TDigest({ path: d, compression: 100, partitionSize: 65536, metaPartitionSize: 16384 });
            for (let i = 0; i < 100; i++) x.add(i);
            await x.persist({ full: true }); x.close();
            return () => rawMmapds.TDigest.open({ path: d, readOnly: true });
        }],
    ]) {
        const d = mkDir(`cor_${name}`);
        const opener = await setup(d);
        const idxPath = d.join("idx.mds");
        const idxOrig = F.readBytes(idxPath);
        const idxBad = idxOrig.slice();
        idxBad[0] ^= 0xff;
        F.writeFile(idxPath, idxBad);
        a.throws(opener, /corrupt/i, `${name}.open rejects corrupted idx.mds`);
        F.writeFile(idxPath, idxOrig);

        const slabPath = d.join("s00000000.part");
        const slabOrig = F.readBytes(slabPath);
        const slabBad = slabOrig.slice();
        slabBad[16] ^= 0x55;
        F.writeFile(slabPath, slabBad);
        a.throws(opener, /corrupt/i, `${name}.open rejects corrupted s00000000.part`);
        F.writeFile(slabPath, slabOrig);
        const okInst = opener();
        a.eq(await okInst.verify(), true, `${name} clean verify after restore`);
        okInst.close();
    }
});

// 7. SortedMap oracle, XArray mark-clearing/eraseRange/BigInt edges, RangeMap/RangeSet randomized oracles,
// IntervalTree blob compact, TDigest full suite + drift stress, memory/disk mode parity, concurrency & Date re-entrancy
t.test("7. SortedMap oracle, XArray eraseRange/unmark, RangeMap/RangeSet random oracles, TDigest drift & re-entrancy", async (a) => {
    const rng = makeStorageRng(0x30307);

    // 7a. Mode-aware (memory + disk) heap->mmap promotion on first async call across M.*
    {
        const btM = new M.BTree({ partitionSize: 65536, metaPartitionSize: 16384 });
        for (let i = 0; i < 60; i++) btM.set(i, `m_${i}`);
        const p = await btM.scan(10, 20, { limit: 5 });
        a.eq(p.items.length, 5, "M.BTree scan works in current mode");
        a.eq(p.done, false);
        a.eq((await btM.getMany([10, 999]))[0], "m_10");
        a.eq(await btM.verify(), true);
        btM.close();

        const xaM = new M.XArray({ partitionSize: 65536, metaPartitionSize: 16384 });
        xaM.set(1, "a"); xaM.set(2n ** 53n - 1n, "max_safe"); xaM.set(2n ** 53n, "first_bigint");
        xaM.mark(1, 0, true); xaM.mark(2n ** 53n - 1n, 0, true);
        a.throws(() => xaM.mark(1, 0, "false"), TypeError, "XArray.mark rejects non-boolean on");
        a.eq(typeof xaM.next(2n ** 53n - 1n)[0], "number", "2^53-1 returns number");
        a.eq(typeof xaM.next(2n ** 53n)[0], "bigint", "2^53 returns bigint");
        a.eq(xaM.mark(1, 0, false), true, "XArray.mark(..., false) clears mark");
        a.eq(xaM.isMarked(1, 0), false);
        a.eq(xaM.nextMarked(0, 0)[0], Number(2n ** 53n - 1n));
        a.eq(xaM.eraseRange(10, 5), 0, "inverted eraseRange is 0");
        a.eq(xaM.eraseRange(0, 2n ** 53n - 1n), 2, "eraseRange removes marked & unmarked");
        a.eq(xaM.nextMarked(0, 0), undefined, "mark cleared after eraseRange");
        const xs = await xaM.scan(0, 2n ** 64n - 1n, { limit: 10 });
        a.eq(xs.items.length, 1);
        a.eq(xs.items[0][0], 2n ** 53n);
        a.eq(xs.done, true);
        xaM.close();
    }

    // 7b. SortedMap full oracle + strict scan limit validation + compact()
    {
        const dSm = mkDir("smap_full");
        const sm = new rawMmapds.SortedMap({ path: dSm, partitionSize: 65536, metaPartitionSize: 16384 });
        const nSm = sanScale(8000, 4000);
        const v120 = "S".repeat(120);
        for (let i = 0; i < nSm; i++) sm.set(i * 2, v120 + i);
        a.eq(sm.size, nSm);
        a.eq(sm.firstKey(), 0);
        a.eq(sm.lastKey(), (nSm - 1) * 2);
        a.eq(sm.floorKey(201), 200);
        a.eq(sm.ceilKey(201), 202);
        a.eq(sm.rangeQuery(100, 110).length, 6);
        let badLim = false;
        try { await sm.scan(0, 100, { limit: "5" }); } catch { badLim = true; }
        a.eq(badLim, true, "SortedMap.scan rejects string limit");
        badLim = false;
        try { await sm.scan(0, 100, { limit: 4294967297 }); } catch { badLim = true; }
        a.eq(badLim, true, "SortedMap.scan rejects 2^32+1 limit wrap");
        badLim = false;
        try { await sm.scan(0, 100, () => {}); } catch { badLim = true; }
        a.eq(badLim, true, "SortedMap.scan rejects function options");
        await sm.persist({ full: false });
        const bDisk = sm.stats().diskBytes;
        for (let i = 0; i < nSm; i += 2) sm.delete(i * 2);
        await sm.compact();
        await sm.persist({ full: false });
        a.ok(sm.stats().diskBytes < bDisk * 0.72, "SortedMap compact reclaims >28% disk");
        a.eq(await sm.verify(), true);
        sm.close();
    }

    // 7c. RangeMap & RangeSet randomized overlapping differential oracles + post-split blob compact + zero-leak inverted put
    {
        const dRm = mkDir("rm_rand");
        const rm = new rawMmapds.RangeMap({ path: dRm, partitionSize: 65536, metaPartitionSize: 16384 });
        const dRs = mkDir("rs_rand");
        const rs = new rawMmapds.RangeSet({ path: dRs, partitionSize: 65536, metaPartitionSize: 16384 });
        const arrM = new Array(200).fill(undefined);
        const arrS = new Uint8Array(200);
        for (let step = 0; step < 300; step++) {
            const lo = rng.int(0, 195);
            const hi = lo + rng.int(1, 20);
            const clampedHi = Math.min(hi, 200);
            if (step % 3 === 0) {
                rm.remove(lo, clampedHi);
                rs.remove(lo, clampedHi);
                for (let x = lo; x < clampedHi; x++) { arrM[x] = undefined; arrS[x] = 0; }
            } else {
                const v = `val_${step}_${"X".repeat(step % 40)}`;
                rm.put(lo, clampedHi, v);
                rs.add(lo, clampedHi);
                for (let x = lo; x < clampedHi; x++) { arrM[x] = v; arrS[x] = 1; }
            }
        }
        // Verify inverted RangeMap.put allocates zero blob parts
        const partsBefore = rm.stats().partCount;
        for (let i = 0; i < 40; i++) rm.put(50, 10, "L".repeat(8000));
        a.eq(rm.stats().partCount, partsBefore, "inverted RangeMap.put leaks 0 blob parts");
        for (let x = 0; x < 200; x++) {
            a.eq(rm.get(x), arrM[x], `RangeMap oracle[${x}]`);
            a.eq(rs.contains(x), arrS[x] === 1, `RangeSet oracle[${x}]`);
        }
        // Split blob interval -> delete left -> compact -> reopen -> verify right survives!
        rm.put(500, 700, { big: "Z".repeat(4000), id: 42 });
        rm.remove(550, 600);
        rm.remove(500, 550);
        await rm.compact();
        await rm.persist({ full: false });
        rm.close();
        const rmRo = rawMmapds.RangeMap.open({ path: dRm, readOnly: true });
        a.eq(rmRo.get(650).id, 42);
        a.eq(rmRo.get(650).big.length, 4000);
        rmRo.close();
        rs.close();
    }

    // 7d. IntervalTree blob compact (>32 KiB blobs) + clear + reopen
    {
        const dIv = mkDir("iv_blob_compact");
        const iv = new rawMmapds.IntervalTree({ path: dIv, partitionSize: 65536, metaPartitionSize: 16384 });
        for (let i = 0; i < 120; i++) iv.insert(i * 10, i * 10 + 5, "I".repeat(2000) + i);
        await iv.compact();
        await iv.persist({ full: false });
        a.eq(await iv.verify(), true);
        iv.close();
        const ivRo = rawMmapds.IntervalTree.open({ path: dIv, readOnly: true });
        const h = await ivRo.at(502);
        a.eq(h.length, 1);
        a.eq(h[0][2].length, 2002);
        ivRo.close();
        const ivRw = rawMmapds.IntervalTree.open({ path: dIv });
        ivRw.clear();
        a.eq(ivRw.size, 0);
        ivRw.insert(1, 5, "fresh");
        a.eq((await ivRw.at(3))[0][2], "fresh");
        ivRw.close();
    }

    // 7e. TDigest full API + floating-point weight drift stress + readOnly + compact()
    {
        const dTd = mkDir("td_drift");
        const td = new rawMmapds.TDigest({ path: dTd, compression: 100, partitionSize: 65536, metaPartitionSize: 16384 });
        a.eq(td.count, 0);
        a.eq(td.min, undefined);
        a.eq(td.max, undefined);
        a.eq(td.mean, undefined);
        a.ok(Number.isNaN(td.quantile(0.5)), "empty quantile is NaN");
        // Floating-point drift stress: 1e20 has ULP 16384; adding 200 small-key weights of 8000 (< 0.5 ULP)
        // leaves sm->total unchanged at 1e20 while sorted prefix sums to 1.6e6 + 1e20 > sm->total!
        const dDrift = mkDir("td_fp_drift");
        const tdDrift = new rawMmapds.TDigest({ path: dDrift, compression: 20, partitionSize: 65536, metaPartitionSize: 16384 });
        tdDrift.add(0, 1e20);
        const xs = new Float64Array(175);
        const ws = new Float64Array(175);
        for (let i = 0; i < 4; i++) { xs[i] = -(i + 1); ws[i] = 8000; }
        for (let i = 4; i < 175; i++) { xs[i] = i; ws[i] = 8000; }
        await tdDrift.addMany(xs, ws);
        await tdDrift.compact();
        a.ok(tdDrift.count >= 1e20, "tdDrift compressed without MDS_ERR_FULL");
        a.ok(tdDrift.centroids < 50, `tdDrift tail compressed cleanly (centroids=${tdDrift.centroids})`);
        tdDrift.close();

        td.add(0, 100);
        await td.addMany(xs, ws);
        await td.compact();
        const qs = await td.quantiles([0.0, 0.5, 1.0]);
        a.eq(qs.length, 3);
        const cs = await td.cdfs([0, 400, 800]);
        a.eq(cs.length, 3);
        const td2 = new M.TDigest({ compression: 100 });
        td2.add(1000, 5);
        td.merge(td2);
        td2.close();
        await td.persist({ full: false });
        td.close();

        const tdRo = rawMmapds.TDigest.open({ path: dTd, readOnly: true });
        let roRej = false;
        try { await tdRo.addMany([1, 2]); } catch { roRej = true; }
        a.eq(roRej, true, "readOnly TDigest.addMany rejects");
        roRej = false;
        try { await tdRo.compact(); } catch { roRej = true; }
        a.eq(roRej, true, "readOnly TDigest.compact rejects");
        a.throws(() => tdRo.merge(), /read-?only/i, "readOnly TDigest.merge() throws read-only first");
        tdRo.close();
    }

    // 7f. Re-entrant globalThis.Date mutation & clear() during RangeMap.entries(), SortedMap.rangeQuery(), BTree.scan()
    {
        const dRe = mkDir("reent_date");
        const rm = new rawMmapds.RangeMap({ path: dRe, partitionSize: 65536, metaPartitionSize: 16384 });
        const sm = new M.SortedMap({ partitionSize: 65536, metaPartitionSize: 16384 });
        for (let i = 0; i < 20; i++) {
            const dObj = { when: new Date(1700000000000 + i * 1000), pad: "D".repeat(4000) + i };
            rm.put(i * 10, i * 10 + 5, dObj);
            sm.set(i, dObj);
        }
        const OrigDate = globalThis.Date;
        let firedRm = false;
        let firedSm = false;
        try {
            globalThis.Date = function (...args) {
                if (!firedRm) {
                    firedRm = true;
                    rm.clear();
                    for (let j = 0; j < 20; j++) rm.put(j * 10, j * 10 + 5, "OVERWRITE_".repeat(500));
                }
                return new OrigDate(...args);
            };
            const rEntries = rm.entries();
            a.eq(rEntries.length, 20, "re-entrant RangeMap.entries decoded all 20 pinned blobs");
            a.eq(rEntries[19][2].pad.endsWith("19"), true, "pinned blob 19 intact after re-entrant clear+overwrite");

            globalThis.Date = function (...args) {
                if (!firedSm) {
                    firedSm = true;
                    sm.clear();
                    for (let j = 0; j < 20; j++) sm.set(j, "SM_OVERWRITE_".repeat(500));
                }
                return new OrigDate(...args);
            };
            const sEntries = sm.rangeQuery(0, 19);
            a.eq(sEntries.length, 20, "re-entrant SortedMap.rangeQuery decoded all 20 pinned blobs");
            a.eq(sEntries[19][1].pad.endsWith("19"), true, "pinned SortedMap blob 19 intact");
        } finally {
            globalThis.Date = OrigDate;
        }
        rm.close();
        sm.close();
    }

    // 7g. Multi-block idx.mds (> 16 KiB) drain-to-0 + Promise.all concurrency
    {
        const dDr = mkDir("bt_multiblk_drain");
        const bt = new rawMmapds.BTree({ path: dDr, partitionSize: 65536, metaPartitionSize: 16384 });
        const nMulti = sanScale(22000, 17000);
        for (let i = 0; i < nMulti; i++) bt.set(i * 2, i);
        const st0 = bt.mmapStats();
        a.ok(st0.liveParts >= 8, `multi-block BTree spans >=8 parts (got ${st0.liveParts})`);
        const [v1, sc1] = await Promise.all([
            bt.verify(),
            bt.scan(0, 100, { limit: 10 }),
            bt.persist({ full: false }),
        ]);
        a.eq(v1, true);
        a.eq(sc1.items.length, 10);
        for (let i = 0; i < nMulti - 1; i++) bt.delete(i * 2);
        await bt.persist({ full: false });
        a.eq(bt.delete((nMulti - 1) * 2), true);
        a.eq(bt.size, 0);
        await bt.persist({ full: true });
        a.eq(await bt.verify(), true);
        bt.close();
        const btRw = rawMmapds.BTree.open({ path: dDr });
        a.eq(btRw.size, 0);
        btRw.set(77, "reborn");
        a.eq(btRw.get(77), "reborn");
        a.eq(await btRw.verify(), true);
        btRw.close();
    }
});

await t.run();

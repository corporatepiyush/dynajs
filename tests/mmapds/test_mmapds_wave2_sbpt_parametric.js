// covers: contract dyna:mmapds.* -- Wave 2 mds-sbpt.c (OrderedMap, string RBTree/WBTree/SkipList, ZSet)
// Tests: meta fence index, REAL >256B shared-prefix split (MDS_SBPT_FENCE_TRUNC), embedded NUL keys,
// 0B..2048B key/value tiers, 64KiB..64MiB demand-paging, Split-Block Bloom skip, leaf-merge & blob-defrag compact(),
// readOnly enforcement, drain-to-0 multi-block idx.mds persist/verify, ZSet >2045 duplicate-score splits & special floats,
// concurrent persist/verify/compact, globalThis.Date re-entrancy, strict option rejection, idx.mds & slab corruption.
import { suite } from "../lib/kit.js";
import * as rawMmapds from "dyna:mmapds";
import * as F from "dyna:file";
import { initMmapdsMode } from "./mode_helper.js";
import { sanScale, makeStorageRng } from "../lib/storage_param_kit.js";

const { Path } = F;
const { mmapds: M, mode, cleanup } = await initMmapdsMode(rawMmapds, "wave2_sbpt");
const t = suite(`mmapds-wave2-sbpt-parametric (${mode})`);
const tmpRoot = F.makeTempDir(`dyna-w2-sbpt-${mode}-`);
let seq = 0;
const mkDir = (tag) => new Path(`${tmpRoot}/${tag}_${seq++}`);

t.after(() => {
    F.removeAll(tmpRoot);
    cleanup();
});

function utf8Cmp(a, b) {
    const ba = new TextEncoder().encode(a);
    const bb = new TextEncoder().encode(b);
    const n = Math.min(ba.length, bb.length);
    for (let i = 0; i < n; i++) {
        if (ba[i] !== bb[i]) return ba[i] < bb[i] ? -1 : 1;
    }
    return ba.length < bb.length ? -1 : (ba.length > bb.length ? 1 : 0);
}

// 1. Partition matrix + 64 MiB OS demand-paging + reopen across OrderedMap, string RBTree/WBTree/SkipList, ZSet
t.test("1. Partition matrix (64K/16K..64M/16M) + 64 MiB demand-paging RSS + reopen", async (a) => {
    const configs = [
        [65536, 16384],
        [262144, 65536],
        [67108864, 16777216],
    ];
    for (const [ps, mps] of configs) {
        const d1 = mkDir(`om_${ps}`);
        const om = new rawMmapds.OrderedMap({ path: d1, partitionSize: ps, metaPartitionSize: mps });
        for (let i = 0; i < 180; i++) {
            om.set(`key:${String(i).padStart(6, "0")}:inline_24b`, `val_${ps}_${i}`);
        }
        await om.persist({ full: false });
        const st = om.stats();
        a.eq(st.partitionSize, ps, `OrderedMap ps=${ps}`);
        a.eq(st.metaPartitionSize, mps, `OrderedMap mps=${mps}`);
        if (ps === 67108864) {
            a.ok(st.residentBytes < 16 * 1024 * 1024, `OrderedMap 64M demand-paging residentBytes=${st.residentBytes}`);
        }
        a.eq(await om.verify(), true, `OrderedMap verify ps=${ps}`);
        om.close();

        const om2 = rawMmapds.OrderedMap.open({ path: d1, readOnly: true });
        a.eq(om2.size, 180);
        for (let i = 0; i < 180; i += 11) {
            a.eq(om2.get(`key:${String(i).padStart(6, "0")}:inline_24b`), `val_${ps}_${i}`);
            a.eq(om2.rank(`key:${String(i).padStart(6, "0")}:inline_24b`), i);
            a.eq(om2.at(i)[0], `key:${String(i).padStart(6, "0")}:inline_24b`);
        }
        a.eq(om2.get("key:000050:absent_bloom_miss"), undefined);
        a.eq(await om2.verify(), true);
        om2.close();

        const d2 = mkDir(`zs_${ps}`);
        const zs = new rawMmapds.ZSet({ path: d2, partitionSize: ps, metaPartitionSize: mps });
        for (let i = 0; i < 180; i++) {
            zs.add(`mem:${String(i).padStart(6, "0")}:inline_24b`, i * 1.25);
        }
        await zs.persist({ full: false });
        const zst = zs.stats();
        if (ps === 67108864) {
            a.ok(zst.residentBytes < 16 * 1024 * 1024, `ZSet 64M demand-paging residentBytes=${zst.residentBytes}`);
        }
        a.eq(await zs.verify(), true);
        zs.close();

        const zs2 = rawMmapds.ZSet.open({ path: d2, readOnly: true });
        a.eq(zs2.size, 180);
        a.eq(zs2.countByScore(25.0, 125.0), 81);
        a.eq(zs2.rank("mem:000040:inline_24b"), 40);
        a.eq(zs2.at(40)[0], "mem:000040:inline_24b");
        zs2.close();
    }

    // Also verify string RBTree and string SkipList wrappers end-to-end
    for (const [name, Cls] of [["RBTree", rawMmapds.RBTree], ["SkipList", rawMmapds.SkipList]]) {
        const d = mkDir(`str_${name}`);
        const tr = new Cls({ path: d, keys: "string", partitionSize: 65536, metaPartitionSize: 16384 });
        const n = sanScale(1200, 600);
        for (let i = 0; i < n; i++) tr.set(`s:${String(i).padStart(5, "0")}:inline_str_key`, i * 7);
        a.eq(tr.size, n, `${name} size`);
        a.eq(tr.firstKey(), "s:00000:inline_str_key", `${name} firstKey`);
        a.eq(tr.lastKey(), `s:${String(n - 1).padStart(5, "0")}:inline_str_key`, `${name} lastKey`);
        a.eq(tr.floorKey("s:00100:inline_str_key"), "s:00100:inline_str_key", `${name} floorKey`);
        a.eq(tr.get("s:00100:inline_str_key"), 700, `${name} get`);
        for (let i = 0; i < n; i += 2) tr.delete(`s:${String(i).padStart(5, "0")}:inline_str_key`);
        await tr.compact();
        await tr.persist({ full: false });
        a.eq(await tr.verify(), true, `${name} verify`);
        tr.close();

        const ro = Cls.open({ path: d, readOnly: true });
        a.eq(ro.size, Math.floor(n / 2), `${name} reopen size`);
        a.eq(ro.get("s:00101:inline_str_key"), 707, `${name} reopen hit`);
        a.eq(ro.get("s:00100:inline_str_key"), undefined, `${name} reopen miss`);
        ro.close();
    }
});

// 2. REAL >256B shared-prefix partition splits (MDS_SBPT_FENCE_TRUNC) + NULs + 0B..2048B tiers + differential oracle
t.test("2. REAL >256B shared-prefix fence truncation splits, NUL keys, 0B..2048B tiers, and order-stat oracle", async (a) => {
    const om = new M.OrderedMap({ partitionSize: 65536, metaPartitionSize: 16384 });
    const oracle = new Map();
    const put = (k, v) => { om.set(k, v); oracle.set(k, v); };

    const pfx300 = "P".repeat(300);
    const pfx256 = "P".repeat(256);
    const specialKeys = [
        "", "\0", "\0\0", "\0\x01", "a", "a\0", "a\0\0", "a\0\x01", "a\x01",
        "x".repeat(14), "x".repeat(15), "x".repeat(32), "x".repeat(64), "x".repeat(65),
        "y".repeat(255), "y".repeat(256), "y".repeat(257), "z".repeat(2048),
        pfx256, pfx300,
    ];
    for (let i = 0; i < specialKeys.length; i++) put(specialKeys[i], `sp_${i}`);

    // Insert >= 2400 keys sharing the exact 300B prefix (each entry = 32B KV in 64KiB leaf => >2045 => GUARANTEED split inside pfx300!)
    const nShared = sanScale(2500, 2200);
    for (let i = 0; i < nShared; i++) {
        put(pfx300 + String(i).padStart(6, "0"), { idx: i, tag: "s" + i });
    }
    a.ok(om.stats().liveParts >= 2, `>256B shared-prefix keys MUST split into >=2 leaves (got ${om.stats().liveParts})`);

    // Query shorter <=256B prefix equal to truncated fence (hits klen <= fl branch!)
    a.eq(om.get(pfx256), `sp_${specialKeys.indexOf(pfx256)}`, "exact 256B prefix hit under FENCE_TRUNC");
    a.eq(om.get("P".repeat(200)), undefined, "shorter 200B prefix miss under FENCE_TRUNC");
    a.eq(om.ceilKey(pfx256), pfx256, "ceilKey at exact 256B truncated fence");
    a.eq(om.higherKey(pfx256), pfx300, "higherKey past exact 256B truncated fence");

    // Delete max keys right at partition split boundaries inside pfx300 (exercises fence replacement with FENCE_TRUNC!)
    for (let i = 950; i < 1150; i++) {
        const k = pfx300 + String(i).padStart(6, "0");
        a.eq(om.delete(k), true, `delete shared-prefix boundary key ${i}`);
        oracle.delete(k);
    }

    // Add medium 15..64B inline-arena keys
    const nMed = sanScale(1400, 900);
    const rng = makeStorageRng(0x20260202);
    for (let i = 0; i < nMed; i++) {
        const len = 15 + (i % 50);
        const k = `m:${String(i).padStart(5, "0")}:` + "q".repeat(Math.max(0, len - 8));
        const v = i % 3 === 0 ? i : (i % 3 === 1 ? "val:" + "v".repeat(i % 90) : new Uint8Array([i & 255, (i >> 8) & 255, 7]));
        put(k, v);
    }

    // Overwrite 10% + delete 10%
    const allBefore = [...oracle.keys()].sort(utf8Cmp);
    for (let i = 0; i < allBefore.length; i += 10) {
        if (i % 20 === 0) {
            a.eq(om.delete(allBefore[i]), true, `delete key #${i}`);
            oracle.delete(allBefore[i]);
        } else {
            put(allBefore[i], `updated_${i}`);
        }
    }

    const sorted = [...oracle.keys()].sort(utf8Cmp);
    a.eq(om.size, sorted.length, "exact size after mixed tiers + deletes");
    a.eq(om.firstKey(), sorted[0], "firstKey exact");
    a.eq(om.lastKey(), sorted[sorted.length - 1], "lastKey exact");

    for (let q = 0; q < 250; q++) {
        const idx = rng.int(0, sorted.length - 1);
        const k = sorted[idx];
        a.eq(om.has(k), true, `has(${idx})`);
        a.eq(om.rank(k), idx, `rank(${idx})`);
        a.eq(om.at(idx)[0], k, `at(${idx}) key`);
        a.eq(om.floorKey(k), k, `floorKey exact`);
        a.eq(om.ceilKey(k), k, `ceilKey exact`);
        if (idx > 0) a.eq(om.lowerKey(k), sorted[idx - 1], `lowerKey(${idx})`);
        if (idx + 1 < sorted.length) a.eq(om.higherKey(k), sorted[idx + 1], `higherKey(${idx})`);
        a.eq(om.get(k + "\xff_absent"), undefined, `Bloom/miss absent(${idx})`);
    }

    // Prefix & forward/reverse rangeQuery across truncated-fence leaves
    const pfxRes = om.prefix(pfx300, { limit: 35 });
    const wantPfx = sorted.filter((k) => k.startsWith(pfx300)).slice(0, 35);
    a.eq(pfxRes.length, wantPfx.length, "prefix count");
    for (let i = 0; i < wantPfx.length; i++) a.eq(pfxRes[i][0], wantPfx[i], `prefix[${i}]`);

    const loIdx = Math.floor(sorted.length * 0.25);
    const hiIdx = loIdx + 30;
    const rqFwd = om.rangeQuery(sorted[loIdx], sorted[hiIdx]);
    const rqRev = om.rangeQuery(sorted[loIdx], sorted[hiIdx], { reverse: true });
    a.eq(rqFwd.length, 31);
    a.eq(rqRev.length, 31);
    for (let i = 0; i < 31; i++) {
        a.eq(rqFwd[i][0], sorted[loIdx + i]);
        a.eq(rqRev[i][0], sorted[hiIdx - i]);
    }

    // deleteRange across partition boundaries
    const drLo = sorted[Math.floor(sorted.length * 0.3)];
    const drHi = sorted[Math.floor(sorted.length * 0.6)];
    const expectedDel = sorted.filter((k) => utf8Cmp(k, drLo) >= 0 && utf8Cmp(k, drHi) <= 0);
    const gotDel = om.deleteRange(drLo, drHi);
    a.eq(gotDel, expectedDel.length, "deleteRange removed count");
    for (const k of expectedDel) oracle.delete(k);
    a.eq(om.size, oracle.size, "size after deleteRange");
    const afterDr = [...oracle.keys()].sort(utf8Cmp);
    for (let i = 0; i < afterDr.length; i += 29) {
        a.eq(om.rank(afterDr[i]), i, `rank after deleteRange #${i}`);
        a.eq(om.at(i)[0], afterDr[i], `at after deleteRange #${i}`);
    }

    a.eq(await om.verify(), true);
    om.close();
});

// 3. Leaf arena growth (64K->128K->256K) + 50%/90% delete + compact() REAL disk reclamation (OrderedMap, WBTree, ZSet)
t.test("3. P8 50% & 90% delete + compact() reclaims >28% disk & merges leaves across OrderedMap, WBTree, ZSet", async (a) => {
    const N = sanScale(4500, 1800);
    const val256 = "V".repeat(248);

    // 3a. OrderedMap on disk
    const dOm = mkDir("om_compact");
    const om = new rawMmapds.OrderedMap({ path: dOm, partitionSize: 65536, metaPartitionSize: 16384 });
    for (let i = 0; i < N; i++) {
        om.set(`k:${String(i).padStart(7, "0")}:inline_key_32b`, val256 + String(i).padStart(8, "0"));
    }
    await om.persist({ full: false });
    const stBefore = om.stats();
    a.ok(stBefore.liveParts >= 4, `OrderedMap spread across ${stBefore.liveParts} partitions before delete`);

    for (let i = 0; i < N; i += 2) {
        a.eq(om.delete(`k:${String(i).padStart(7, "0")}:inline_key_32b`), true);
    }
    await om.compact();
    await om.persist({ full: false });
    const stAfter50 = om.stats();
    a.ok(stAfter50.diskBytes < stBefore.diskBytes * 0.72,
        `OrderedMap compact() must reclaim >28% disk: before=${stBefore.diskBytes}, after=${stAfter50.diskBytes}`);
    a.ok(stAfter50.liveParts < stBefore.liveParts,
        `OrderedMap compact() merged leaves/blobs: before=${stBefore.liveParts}, after=${stAfter50.liveParts}`);
    a.eq(await om.verify(), true);
    for (let i = 0; i < N; i += 17) {
        const k = `k:${String(i).padStart(7, "0")}:inline_key_32b`;
        if (i % 2 === 1) a.eq(om.get(k), val256 + String(i).padStart(8, "0"));
        else a.eq(om.get(k), undefined);
    }

    // 3 churn waves: delete 90%, compact, re-insert -> disk stays bounded
    const diskWave0 = stBefore.diskBytes;
    for (let w = 0; w < 3; w++) {
        const curKeys = om.keys();
        for (let i = 0; i < curKeys.length; i++) {
            if (i % 10 !== 0) om.delete(curKeys[i]);
        }
        await om.compact();
        for (let i = 0; i < N; i += 2) {
            om.set(`w${w}:${String(i).padStart(7, "0")}:churn_key`, val256 + String(i).padStart(8, "0"));
        }
        await om.compact();
        await om.persist({ full: false });
        a.ok(om.stats().diskBytes <= diskWave0 * 1.5, `OrderedMap churn wave ${w} bounded disk`);
    }
    a.eq(await om.verify(), true);
    om.close();

    // 3a-ii. Pure inline-value OrderedMap (0 blob parts): 50% delete + compact() MUST merge sparse leaves!
    const dOmLeaf = mkDir("om_leaf_merge");
    const omL = new rawMmapds.OrderedMap({ path: dOmLeaf, partitionSize: 65536, metaPartitionSize: 16384 });
    const nLeaf = sanScale(6500, 3200);
    for (let i = 0; i < nLeaf; i++) {
        omL.set(`lf:${String(i).padStart(7, "0")}:inline_key_24b`, i);
    }
    const lfBefore = omL.stats().liveParts;
    a.ok(lfBefore >= 4, `inline OrderedMap spans >=4 leaf parts (got ${lfBefore})`);
    for (let i = 0; i < nLeaf; i += 2) omL.delete(`lf:${String(i).padStart(7, "0")}:inline_key_24b`);
    await omL.compact();
    const lfAfter = omL.stats().liveParts;
    a.ok(lfAfter <= Math.ceil(lfBefore * 0.65),
        `inline OrderedMap compact() MUST merge leaves: before=${lfBefore}, after=${lfAfter}`);
    a.eq(omL.size, Math.floor(nLeaf / 2));
    a.eq(omL.get("lf:0000101:inline_key_24b"), 101);
    a.eq(omL.get("lf:0000100:inline_key_24b"), undefined);
    a.eq(await omL.verify(), true);
    omL.close();

    // 3b. String-key WBTree with 256 KiB partitionSize: grow arena_end 64K -> 128K -> 256K then delete 90% & compact shrink
    const dWb = mkDir("wb_str");
    const wb = new rawMmapds.WBTree({ path: dWb, keys: "string", partitionSize: 262144, metaPartitionSize: 16384 });
    const nWb = sanScale(4200, 2600);
    for (let i = 0; i < nWb; i++) {
        wb.set(`wb:${String(i).padStart(6, "0")}:medium_key_name_36b`, i * 3);
    }
    a.eq(wb.size, nWb);
    a.eq(wb.rank("wb:000500:medium_key_name_36b"), 500);
    a.eq(wb.at(500)[1], 1500);
    for (let i = 0; i < nWb; i++) {
        if (i % 10 !== 0) wb.delete(`wb:${String(i).padStart(6, "0")}:medium_key_name_36b`);
    }
    await wb.compact();
    await wb.persist({ full: false });
    a.eq(await wb.verify(), true);
    wb.close();
    const wbRo = rawMmapds.WBTree.open({ path: dWb, readOnly: true });
    a.eq(wbRo.size, Math.ceil(nWb / 10));
    a.eq(wbRo.get("wb:000500:medium_key_name_36b"), 1500);
    a.eq(wbRo.get("wb:000501:medium_key_name_36b"), undefined);
    wbRo.close();

    // 3c. ZSet on disk: 50% delete + compact() reclaims >28% disk, score range/count exact across multi-partitions
    const dZs = mkDir("zs_compact");
    const zs = new rawMmapds.ZSet({ path: dZs, partitionSize: 65536, metaPartitionSize: 16384 });
    const nZs = sanScale(6000, 2400);
    for (let i = 0; i < nZs; i++) {
        zs.add(`member:${String(i).padStart(7, "0")}:payload_${"x".repeat(48)}`, (i % 500) * 1.0 + (i / nZs) * 0.1);
    }
    await zs.persist({ full: false });
    const zBefore = zs.stats();
    a.ok(zBefore.liveParts >= 4, `ZSet spread across ${zBefore.liveParts} parts`);

    const allEnts = zs.entries();
    const wantInRange = allEnts.filter(([, sc]) => sc >= 100.0 && sc <= 350.0);
    a.eq(zs.countByScore(100.0, 350.0), wantInRange.length, "ZSet multi-part countByScore exact");
    const fwdSlice = zs.rangeByScore(100.0, 350.0, { offset: 50, limit: 40 });
    a.eq(fwdSlice.length, 40);
    for (let i = 0; i < 40; i++) a.eq(fwdSlice[i][0], wantInRange[50 + i][0], `ZSet rangeByScore fwd[${i}]`);
    const revSlice = zs.rangeByScore(100.0, 350.0, { reverse: true, offset: 30, limit: 40 });
    a.eq(revSlice.length, 40);
    for (let i = 0; i < 40; i++) a.eq(revSlice[i][0], wantInRange[wantInRange.length - 1 - 30 - i][0], `ZSet rangeByScore rev[${i}]`);

    for (let i = 0; i < nZs; i += 2) {
        a.eq(zs.delete(`member:${String(i).padStart(7, "0")}:payload_${"x".repeat(48)}`), true);
    }
    await zs.compact();
    await zs.persist({ full: false });
    const zAfter = zs.stats();
    a.ok(zAfter.diskBytes < zBefore.diskBytes * 0.72,
        `ZSet compact() must reclaim >28% disk: before=${zBefore.diskBytes}, after=${zAfter.diskBytes}`);
    a.eq(await zs.verify(), true);
    const remEnts = zs.entries();
    a.eq(remEnts.length, Math.floor(nZs / 2));
    for (let i = 0; i < remEnts.length; i += 97) {
        a.eq(zs.rank(remEnts[i][0]), i, `ZSet rank after compact #${i}`);
        a.eq(zs.revRank(remEnts[i][0]), remEnts.length - 1 - i, `ZSet revRank after compact #${i}`);
        a.eq(zs.at(i)[0], remEnts[i][0], `ZSet at after compact #${i}`);
    }
    const pmin = zs.popMin();
    const pmax = zs.popMax();
    a.eq(pmin[0], remEnts[0][0], "ZSet popMin exact after compact");
    a.eq(pmax[0], remEnts[remEnts.length - 1][0], "ZSet popMax exact after compact");
    zs.close();

    // 3d. Pure inline-member ZSet (0 blob parts, hash_cap stays 16384 after 50% delete):
    //     compact() can ONLY shrink liveParts by merging sparse seq partitions!
    const dZsLeaf = mkDir("zs_leaf_merge");
    const zsL = new rawMmapds.ZSet({ path: dZsLeaf, partitionSize: 65536, metaPartitionSize: 16384 });
    const nZsL = sanScale(10600, 5300);
    for (let i = 0; i < nZsL; i++) zsL.add(`m${String(i).padStart(7, "0")}`, i * 1.0);
    const zlfBefore = zsL.stats().liveParts;
    a.ok(zlfBefore >= 5, `inline ZSet spans >=5 seq+hash parts (got ${zlfBefore})`);
    for (let i = 0; i < nZsL; i += 2) zsL.delete(`m${String(i).padStart(7, "0")}`);
    await zsL.compact();
    const zlfAfter = zsL.stats().liveParts;
    a.ok(zlfAfter <= zlfBefore - 2,
        `inline ZSet compact() MUST merge seq partitions: before=${zlfBefore}, after=${zlfAfter}`);
    a.eq(zsL.size, Math.floor(nZsL / 2));
    a.eq(zsL.score("m0000101"), 101.0);
    a.eq(zsL.score("m0000100"), undefined);
    a.eq(await zsL.verify(), true);
    zsL.close();
});

// 4. ZSet duplicate-score >2045 multi-partition tie-breaking, shared 8B prefixes, -0/±Inf/NaN, incrBy, removeRange
t.test("4. ZSet >2045 duplicate-score multi-partition tie-breaking, special floats, incrBy & removeRange", async (a) => {
    const zs = new M.ZSet({ partitionSize: 65536, metaPartitionSize: 16384 });
    // >2045 identical-score members sharing identical 8-byte prefix ("samepfx_") -> splits across >=2 seq parts!
    const nDup = sanScale(2600, 2200);
    for (let i = 0; i < nDup; i++) {
        zs.add(`samepfx_${String(i).padStart(6, "0")}`, 42.0);
    }
    a.eq(zs.size, nDup);
    a.eq(zs.countByScore(42.0, 42.0), nDup, "countByScore all duplicate scores");
    a.eq(zs.rank("samepfx_000000"), 0);
    a.eq(zs.rank(`samepfx_${String(nDup - 1).padStart(6, "0")}`), nDup - 1);
    a.eq(zs.rank("samepfx_001500"), 1500, "rank in 2nd partition with exact (score, pfx8) tie");

    // Special floats: -Infinity, -0.0 normalized to +0.0, +Infinity, NaN rejected
    zs.add("neg_inf", -Infinity);
    zs.add("neg_zero", -0.0);
    zs.add("pos_inf", Infinity);
    a.eq(Object.is(zs.score("neg_zero"), 0), true, "-0.0 normalized to +0.0");
    a.eq(zs.rank("neg_inf"), 0, "-Infinity at rank 0");
    a.eq(zs.rank("pos_inf"), zs.size - 1, "+Infinity at last rank");
    a.throws(() => zs.add("bad_nan", NaN), /./, "NaN score rejected");
    a.throws(() => zs.incrBy("neg_inf", Infinity), /./, "incrBy producing NaN rejected");

    a.eq(zs.incrBy("neg_zero", 5.5), 5.5, "incrBy updates score");
    a.eq(zs.score("neg_zero"), 5.5);

    // removeRangeByScore + removeRangeByRank
    const rmRank = zs.removeRangeByRank(10, 29);
    a.eq(rmRank, 20, "removeRangeByRank exact count");
    const rmScore = zs.removeRangeByScore(42.0, 42.0);
    a.eq(rmScore, nDup - 20, "removeRangeByScore clears remaining 42.0 ties");
    a.eq(zs.size, 3, "only -Inf, neg_zero(5.5), +Inf remain");
    a.eq(await zs.verify(), true);
    zs.close();
});

// 5. readOnly refusal, strict option rejection, drain-to-0 multi-block idx.mds, concurrent persist, Date re-entrancy
t.test("5. readOnly refusals, strict options, drain-to-0 multi-block idx.mds, concurrent persist & Date re-entrancy", async (a) => {
    // 5a. Multi-block idx.mds (>16KiB -> >=18 partitions) drained to size 1, persisted clean,
    //     then final delete (size 1 -> 0) persisted, verified, reopened, re-inserted
    const dDrain = mkDir("om_drain0");
    const om = new rawMmapds.OrderedMap({ path: dDrain, partitionSize: 65536, metaPartitionSize: 16384 });
    const nDrain = sanScale(18000, 12000);
    for (let i = 0; i < nDrain; i++) {
        om.set(`dr:${String(i).padStart(7, "0")}:` + "a".repeat(28), i);
    }
    await om.persist({ full: false });
    a.ok(om.stats().liveParts >= 10, `drain-to-0 test spread across ${om.stats().liveParts} partitions`);
    for (let i = 0; i < nDrain - 1; i++) {
        a.eq(om.delete(`dr:${String(i).padStart(7, "0")}:` + "a".repeat(28)), true);
    }
    a.eq(om.size, 1, "1 key remaining before clean persist");
    await om.persist({ full: false });
    a.eq(om.delete(`dr:${String(nDrain - 1).padStart(7, "0")}:` + "a".repeat(28)), true);
    a.eq(om.size, 0, "drained to 0");
    await om.persist({ full: true });
    a.eq(await om.verify(), true, "verify after drain-to-0");
    om.close();

    const omRo = rawMmapds.OrderedMap.open({ path: dDrain, readOnly: true });
    a.eq(omRo.size, 0, "reopened drained store size 0");
    a.eq(await omRo.verify(), true, "reopened drained store verify");

    // readOnly mutation refusals (including 0-arg delete(), clear, deleteRange, compact, persist)
    a.throws(() => omRo.set("x", 1), /read-?only/i, "readOnly OrderedMap.set");
    a.throws(() => omRo.delete("x"), /read-?only/i, "readOnly OrderedMap.delete");
    a.throws(() => omRo.delete(), /read-?only/i, "readOnly OrderedMap.delete() 0-arg");
    a.throws(() => omRo.deleteRange("a", "z"), /read-?only/i, "readOnly OrderedMap.deleteRange");
    a.throws(() => omRo.clear(), /read-?only/i, "readOnly OrderedMap.clear");
    let rdReject = false;
    try { await omRo.compact(); } catch { rdReject = true; }
    a.eq(rdReject, true, "readOnly OrderedMap.compact rejects");
    rdReject = false;
    try { await omRo.persist(); } catch { rdReject = true; }
    a.eq(rdReject, true, "readOnly OrderedMap.persist rejects");
    omRo.close();

    // Reopen RW and re-insert into drained store
    const omRw = rawMmapds.OrderedMap.open({ path: dDrain });
    omRw.set("after_drain_key", "works");
    a.eq(omRw.size, 1);
    a.eq(omRw.get("after_drain_key"), "works");

    // 5b. Strict option rejection on prefix, rangeQuery, persist
    a.throws(() => omRw.prefix("a", { bogus: 1 }), TypeError, "prefix rejects unknown key");
    a.throws(() => omRw.prefix("a", null), TypeError, "prefix rejects null opts");
    a.throws(() => omRw.prefix("a", { limit: -1 }), /RangeError|TypeError|limit/i, "prefix rejects negative limit");
    a.throws(() => omRw.rangeQuery("a", "z", { bogus: 1 }), TypeError, "rangeQuery rejects unknown key");
    a.throws(() => omRw.rangeQuery("a", "z", null), TypeError, "rangeQuery rejects null opts");
    a.throws(() => omRw.rangeQuery("a", "z", { reverse: "yes" }), TypeError, "rangeQuery rejects non-boolean reverse");
    let persistBad = false;
    try { await omRw.persist(null); } catch { persistBad = true; }
    a.eq(persistBad, true, "persist(null) rejects");

    // 5c. Concurrent Promise.all([persist, persist, verify, compact]) + sync reads
    for (let i = 0; i < 200; i++) omRw.set(`cc:${String(i).padStart(4, "0")}:key`, `val_${i}`);
    const pRes = await Promise.all([
        omRw.persist({ full: false }),
        omRw.persist({ full: true }),
        omRw.verify(),
        omRw.compact(),
        omRw.persist({ full: false }),
    ]);
    a.eq(pRes[2], true, "concurrent verify passed");
    a.eq(omRw.get("cc:0050:key"), "val_50");
    a.eq(await omRw.verify(), true, "verify after concurrent persist/compact");

    // 5d. JS re-entrancy via overridden globalThis.Date during entries()/rangeQuery()/prefix()
    const dt = new Date(1700000000000);
    omRw.set("dt:01", dt);
    omRw.set("dt:02", dt);
    const OrigDate = globalThis.Date;
    let reentered = 0;
    try {
        globalThis.Date = function (ms) {
            reentered++;
            if (reentered === 1) {
                omRw.set("dt:injected_during_decode", "safe");
                omRw.delete("dt:02");
            }
            return new OrigDate(ms);
        };
        const pfxOut = omRw.prefix("dt:");
        a.ok(pfxOut.length >= 1, "prefix survived Date re-entrancy without UAF");
    } finally {
        globalThis.Date = OrigDate;
    }
    a.ok(reentered >= 1, "Date hook actually fired");
    a.eq(await omRw.verify(), true);
    omRw.close();

    // 5e. ZSet readOnly + strict option checks
    const dZsRo = mkDir("zs_ro");
    const zs = new rawMmapds.ZSet({ path: dZsRo, partitionSize: 65536, metaPartitionSize: 16384 });
    zs.add("a", 1);
    zs.add("b", 2);
    await zs.persist({ full: false });
    zs.close();
    const zsRo = rawMmapds.ZSet.open({ path: dZsRo, readOnly: true });
    a.throws(() => zsRo.add("c", 3), /read-?only/i, "readOnly ZSet.add");
    a.throws(() => zsRo.delete("a"), /read-?only/i, "readOnly ZSet.delete");
    a.throws(() => zsRo.removeRangeByRank(5, 1), /read-?only/i, "readOnly ZSet.removeRangeByRank inverted range");
    a.throws(() => zsRo.removeRangeByScore(10, 1), /read-?only/i, "readOnly ZSet.removeRangeByScore inverted range");
    a.throws(() => zsRo.clear(), /read-?only/i, "readOnly ZSet.clear");
    a.throws(() => zsRo.range(0, 1, { bogus: 1 }), TypeError, "ZSet.range rejects unknown key");
    a.throws(() => zsRo.range(0, 1, null), TypeError, "ZSet.range rejects null opts");
    a.throws(() => zsRo.rangeByScore(0, 10, { offset: -1 }), RangeError, "ZSet.rangeByScore rejects negative offset");
    a.throws(() => zsRo.rangeByScore(0, 10, { reverse: 1 }), TypeError, "ZSet.rangeByScore rejects non-boolean reverse");
    zsRo.close();
});

// 6. P10 Adversarial idx.mds & data slab corruption fail-closed proof for OrderedMap & ZSet
t.test("6. P10 Corrupted idx.mds (magic + interior fields) & data slabs fail closed on OrderedMap and ZSet", async (a) => {
    const d1 = mkDir("om_cor");
    const om = new rawMmapds.OrderedMap({ path: d1, partitionSize: 65536, metaPartitionSize: 16384 });
    for (let i = 0; i < 60; i++) om.set(`ck_${String(i).padStart(4, "0")}_payload_key`, `cv_${i}`);
    await om.persist({ full: true });
    om.close();

    // 6a. Flip magic byte in idx.mds -> open MUST fail closed
    const idxPath = d1.join("idx.mds");
    const idxOrig = F.readBytes(idxPath);
    const idxBad = idxOrig.slice();
    idxBad[0] ^= 0xff;
    F.writeFile(idxPath, idxBad);
    a.throws(() => rawMmapds.OrderedMap.open({ path: d1, readOnly: true }), /corrupt/i,
        "OrderedMap.open rejects corrupted idx.mds magic");
    // 6b. Flip interior field in idx.mds (CRC mismatch / corrupt routing)
    const idxMid = idxOrig.slice();
    idxMid[20] ^= 0x80;
    F.writeFile(idxPath, idxMid);
    a.throws(() => rawMmapds.OrderedMap.open({ path: d1, readOnly: true }), /corrupt/i,
        "OrderedMap.open rejects corrupted idx.mds interior byte");
    F.writeFile(idxPath, idxOrig);

    // 6c. Flip byte in data slab s00000000.part -> open() rejects corrupt slab CRC immediately (both RO & RW)
    const slabPath = d1.join("s00000000.part");
    const slabOrig = F.readBytes(slabPath);
    const slabBad = slabOrig.slice();
    slabBad[100] ^= 0x40;
    F.writeFile(slabPath, slabBad);
    a.throws(() => rawMmapds.OrderedMap.open({ path: d1, readOnly: true }), /corrupt/i,
        "OrderedMap.open (RO) rejects corrupted data slab immediately");
    a.throws(() => rawMmapds.OrderedMap.open({ path: d1 }), /corrupt/i,
        "OrderedMap.open (RW) rejects corrupted data slab immediately");
    F.writeFile(slabPath, slabOrig);
    const omOk = rawMmapds.OrderedMap.open({ path: d1, readOnly: true });
    a.eq(await omOk.verify(), true, "OrderedMap.verify passes after restoring clean slab");
    omOk.close();

    // 6d. Same for ZSet (idx.mds magic + interior + s00000000.part)
    const d2 = mkDir("zs_cor");
    const zs = new rawMmapds.ZSet({ path: d2, partitionSize: 65536, metaPartitionSize: 16384 });
    for (let i = 0; i < 60; i++) zs.add(`zm_${String(i).padStart(4, "0")}_payload_mem`, i * 2.0);
    await zs.persist({ full: true });
    zs.close();

    const zIdxPath = d2.join("idx.mds");
    const zIdxOrig = F.readBytes(zIdxPath);
    const zIdxBad = zIdxOrig.slice();
    zIdxBad[0] ^= 0xff;
    F.writeFile(zIdxPath, zIdxBad);
    a.throws(() => rawMmapds.ZSet.open({ path: d2, readOnly: true }), /corrupt/i,
        "ZSet.open rejects corrupted idx.mds magic");
    const zIdxMid = zIdxOrig.slice();
    zIdxMid[16] ^= 0x80;
    F.writeFile(zIdxPath, zIdxMid);
    a.throws(() => rawMmapds.ZSet.open({ path: d2, readOnly: true }), /corrupt/i,
        "ZSet.open rejects corrupted idx.mds interior byte");
    F.writeFile(zIdxPath, zIdxOrig);

    const zSlabPath = d2.join("s00000000.part");
    const zSlabOrig = F.readBytes(zSlabPath);
    const zSlabBad = zSlabOrig.slice();
    zSlabBad[100] ^= 0x40;
    F.writeFile(zSlabPath, zSlabBad);
    a.throws(() => rawMmapds.ZSet.open({ path: d2, readOnly: true }), /corrupt/i,
        "ZSet.open (RO) rejects corrupted data slab immediately");
    a.throws(() => rawMmapds.ZSet.open({ path: d2 }), /corrupt/i,
        "ZSet.open (RW) rejects corrupted data slab immediately");
    F.writeFile(zSlabPath, zSlabOrig);
    const zsOk = rawMmapds.ZSet.open({ path: d2, readOnly: true });
    a.eq(await zsOk.verify(), true, "ZSet.verify passes after restoring clean slab");
    zsOk.close();
});

await t.run();

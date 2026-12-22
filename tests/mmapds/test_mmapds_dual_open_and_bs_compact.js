// covers: contract dyna:mmapds.* -- RBTree/WBTree/SkipList dual-mode open (numeric/string), rw/ro reopen, locks, corruption, concurrent async, and BitSet sparse page-preserving compact boundaries
import { suite } from "../lib/kit.js";
import * as M from "dyna:mmapds";
import * as F from "dyna:file";
import { sanScale } from "../lib/parametric.js";
import {
    cloneStoreDir, corruptBothMetaSlots,
} from "../lib/storage_param_kit.js";

const { Path } = F;
const t = suite("mmapds-dual-open-and-bs-compact");
const tmpRoot = F.makeTempDir("dyna-mds-dual-bs-");
let seq = 0;
const mkDir = (tag) => new Path(`${tmpRoot}/${tag}_${seq++}`);

t.after(() => F.removeAll(tmpRoot));

// ============================================================================
// 1. Dual-mode mds_ord_open_dual() torture: RBTree, WBTree, SkipList (number + string)
// ============================================================================
t.test("RBTree/WBTree/SkipList dual-mode writable reopen, blobs, locks, wrong-kind, corruption, and async", async (a) => {
    const bigBlob = "X".repeat(70 * 1024); // > 64 KiB multi-chunk blob
    const longKey = "long_string_key_exceeding_14_byte_inline_sso_prefix_";

    for (const clsName of ["RBTree", "WBTree", "SkipList"]) {
        const Cls = M[clsName];
        for (const keyMode of ["number", "string"]) {
            const dir = mkDir(`dual_${clsName}_${keyMode}`);
            const kOf = (i) => keyMode === "string"
                ? (i % 3 === 0 ? `${longKey}${String(i).padStart(5, "0")}` : `k${String(i).padStart(5, "0")}`)
                : i * 1.5 - 50;

            const inst = new Cls({ path: dir, keys: keyMode, partitionSize: 65536, metaPartitionSize: 16384 });
            const ref = new Map();
            const N = sanScale(300, 100);
            for (let i = 0; i < N; i++) {
                const k = kOf(i);
                const v = i === 10 ? bigBlob : (i % 4 === 0 ? { idx: i, tag: `payload_${i}_long_string` } : i * 7);
                inst.set(k, v);
                ref.set(k, v);
            }
            for (let i = 0; i < N; i += 3) {
                const k = kOf(i);
                inst.delete(k);
                ref.delete(k);
            }
            await inst.compact();
            await inst.persist({ full: false });
            await inst.persist({ full: true });
            a.eq(await inst.verify(), true, `${clsName}(${keyMode}) initial verify`);

            // Dual-open writable while open MUST fail closed (no fd/memory leak)
            a.throws(() => Cls.open({ path: dir }), undefined, `${clsName}(${keyMode}) dual rw open locked`);
            inst.close();

            // Writable reopen via mds_ord_open_dual -> verify -> mutate -> compact -> persist -> concurrent async
            const rw = Cls.open({ path: dir });
            a.eq(rw.stats().readOnly, false, `${clsName}(${keyMode}) rw reopened readOnly=false`);
            a.eq(rw.size, ref.size, `${clsName}(${keyMode}) rw reopened size`);
            a.eq(rw.get(kOf(10)), bigBlob, `${clsName}(${keyMode}) rw reopened >64KiB chunked blob`);

            // Mutate after writable reopen
            for (let i = N; i < N + 40; i++) {
                const k = kOf(i);
                const v = i === N + 5 ? bigBlob + "_v2" : `after_reopen_${i}`;
                rw.set(k, v);
                ref.set(k, v);
            }
            rw.delete(kOf(10));
            ref.delete(kOf(10));

            // Concurrent async verify + persist interleaved with synchronous reads
            const pVerify = rw.verify();
            const pPersist = rw.persist({ full: true });
            a.eq(rw.get(kOf(N + 5)), bigBlob + "_v2", `${clsName}(${keyMode}) sync read during async verify/persist`);
            a.eq(await pVerify, true, `${clsName}(${keyMode}) concurrent verify`);
            await pPersist;

            await rw.compact();
            await rw.persist({ full: true });
            rw.close();

            // Read-only reopen -> full sorted entries oracle parity + reject mutations
            const ro = Cls.open({ path: dir, readOnly: true });
            a.eq(ro.size, ref.size, `${clsName}(${keyMode}) ro final size`);
            a.eq(ro.has(kOf(10)), false, `${clsName}(${keyMode}) deleted chunked blob absent`);
            a.eq(ro.get(kOf(N + 5)), bigBlob + "_v2", `${clsName}(${keyMode}) updated chunked blob intact`);
            const sortedKeys = [...ref.keys()].sort((x, y) => keyMode === "string"
                ? (x < y ? -1 : x > y ? 1 : 0)
                : x - y);
            a.eq(ro.firstKey(), sortedKeys[0], `${clsName}(${keyMode}) firstKey`);
            a.eq(ro.lastKey(), sortedKeys[sortedKeys.length - 1], `${clsName}(${keyMode}) lastKey`);
            if (clsName !== "RBTree") {
                a.eq(ro.rank(sortedKeys[5]), 5, `${clsName}(${keyMode}) rank(5)`);
                a.eq(ro.at(5)[0], sortedKeys[5], `${clsName}(${keyMode}) at(5)`);
            }
            a.throws(() => ro.set(kOf(9999), 1), undefined, `${clsName}(${keyMode}) ro set throws`);
            a.throws(() => ro.delete(sortedKeys[0]), undefined, `${clsName}(${keyMode}) ro delete throws`);
            a.throws(() => ro.clear(), undefined, `${clsName}(${keyMode}) ro clear throws`);
            await a.rejects(ro.compact(), undefined, `${clsName}(${keyMode}) ro compact rejects`);
            ro.close();

            // Corruption fail-closed: both A/B superblocks AND 1-byte slab corruption
            const cMeta = cloneStoreDir(dir, mkDir(`cmeta_${clsName}_${keyMode}`));
            corruptBothMetaSlots(cMeta);
            a.throws(() => Cls.open({ path: cMeta, readOnly: true }), undefined,
                `${clsName}(${keyMode}) corrupt meta.mds fails closed`);

            const cSlab = cloneStoreDir(dir, mkDir(`cslab_${clsName}_${keyMode}`));
            const sp = cSlab.join("s00000000.part");
            const sb = F.readBytes(sp);
            sb[128] ^= 0xff;
            F.writeFile(sp, sb);
            a.throws(() => Cls.open({ path: cSlab, readOnly: true }), undefined,
                `${clsName}(${keyMode}) corrupt slab fails closed`);
        }
    }

    // Wrong-kind open rejection into RBTree / WBTree / SkipList
    const ssDir = mkDir("wrong_sset");
    const ss = new M.SortedSet({ path: ssDir });
    ss.add(1);
    await ss.persist();
    ss.close();

    const omDir = mkDir("wrong_omap");
    const om = new M.OrderedMap({ path: omDir });
    om.set("a", 1);
    await om.persist();
    om.close();

    const btDir = mkDir("wrong_btree");
    const bt = new M.BTree({ path: btDir });
    bt.set(1, "x");
    await bt.persist();
    bt.close();

    for (const clsName of ["RBTree", "WBTree", "SkipList"]) {
        a.throws(() => M[clsName].open({ path: ssDir, readOnly: true }), undefined, `${clsName}.open rejects SortedSet`);
        a.throws(() => M[clsName].open({ path: omDir, readOnly: true }), undefined, `${clsName}.open rejects OrderedMap`);
        a.throws(() => M[clsName].open({ path: btDir, readOnly: true }), undefined, `${clsName}.open rejects BTree`);
    }
});

// ============================================================================
// 2. BitSet sparse page-preserving compact() edge cases (4 KiB / 16 KiB boundaries,
//    0 live partitions, dense+sparse mix, heap->anon promotion, disk parity, multi-slab)
// ============================================================================
t.test("BitSet compact(): exact OS page boundaries across 64 KiB / 256 KiB / 1 MiB in memory and disk", async (a) => {
    // Exact partition byte offsets hitting 4 KiB & 16 KiB OS page boundaries (accounting for 64B dpart header)
    const partByteEdges = [64, 65, 71, 72, 4095, 4096, 8191, 8192, 16383, 16384, 32767, 32768, 65535];

    for (const partSize of [65536, 262144, 1048576]) {
        const bpp = (partSize - 64) * 8;
        const allPayloadBytes = [...partByteEdges, partSize - 1].map((pb) => pb - 64);

        for (const isDisk of [false, true]) {
            const dir = isDisk ? mkDir(`bs_edge_${partSize}`) : undefined;
            const opts = isDisk ? { path: dir, partitionSize: partSize } : { partitionSize: partSize };
            const bs = new M.BitSet(opts);
            const expected = new Set();

            // Allocate 12 partitions, keep partitions 0, 5, 11 with bits at every OS page boundary
            for (let blk = 0; blk < 12; blk++) {
                if (blk === 0 || blk === 5 || blk === 11) {
                    for (const bo of allPayloadBytes) {
                        const b0 = blk * bpp + bo * 8;
                        const b7 = blk * bpp + bo * 8 + 7;
                        bs.set(b0);
                        bs.set(b7);
                        expected.add(b0);
                        expected.add(b7);
                    }
                } else {
                    // Populate and later clear middle partitions so compact reclaims them
                    bs.set(blk * bpp + 17);
                    bs.set(blk * bpp + 4096 * 8 + 3);
                }
            }
            const resBefore = bs.mmapStats().residentBytes;
            for (let blk = 0; blk < 12; blk++) {
                if (blk !== 0 && blk !== 5 && blk !== 11) {
                    bs.clear(blk * bpp + 17);
                    bs.clear(blk * bpp + 4096 * 8 + 3);
                }
            }

            await bs.compact();
            const stAfter = bs.mmapStats();
            a.eq(stAfter.liveParts, 3, `BitSet(${partSize},disk=${isDisk}) liveParts=3 after compact`);
            if (!isDisk && partSize >= 262144) {
                a.ok(stAfter.residentBytes < 3 * partSize,
                    `BitSet(${partSize}) sparse compact stays well below dense 3*partSize (got ${stAfter.residentBytes})`);
            }
            a.eq(bs.count, expected.size, `BitSet(${partSize},disk=${isDisk}) exact count after compact`);
            for (const bit of expected) {
                a.eq(bs.get(bit), true, `BitSet(${partSize},disk=${isDisk}) preserved boundary bit ${bit}`);
                if (bit > 0 && !expected.has(bit - 1))
                    a.eq(bs.get(bit - 1), false, `neighbor bit ${bit - 1} stayed clear`);
            }

            // Re-allocate freshly reclaimed slots and verify zero stale bits!
            const freshBlk = 15;
            bs.set(freshBlk * bpp + 1);
            a.eq(bs.get(freshBlk * bpp + 17), false, "no stale bit 17 in reused slot");
            a.eq(bs.get(freshBlk * bpp + 4096 * 8 + 3), false, "no stale bit 32771 in reused slot");
            a.eq(bs.count, expected.size + 1, "count exact after reuse");

            if (isDisk) {
                await bs.persist({ full: true });
                a.eq(await bs.verify(), true, `BitSet(${partSize}) disk verify after compact`);
                bs.close();
                const ro = M.BitSet.open({ path: dir, readOnly: true });
                a.eq(ro.count, expected.size + 1, `BitSet(${partSize}) reopened count`);
                for (const bit of expected) a.eq(ro.get(bit), true, `reopened bit ${bit}`);
                ro.close();
            } else {
                a.ok(stAfter.residentBytes <= resBefore || partSize === 65536, "compact didn't explode memory");
                bs.close();
            }
        }
    }
});

t.test("BitSet compact(): compact to 0 live partitions, dense+sparse mix, heap->anon, and multi-slab", async (a) => {
    const partSize = 65536;
    const bpp = (partSize - 64) * 8;

    // 1. Compact to 0 live partitions (new_bytes === 0) then re-grow cleanly
    const bs0 = new M.BitSet({ partitionSize: partSize });
    for (let blk = 0; blk < 10; blk++) bs0.set(blk * bpp + 42);
    a.eq(bs0.mmapStats().usingMmap, true, "promoted to anon mmap");
    const res0Before = bs0.mmapStats().residentBytes;
    for (let blk = 0; blk < 10; blk++) bs0.clear(blk * bpp + 42);
    await bs0.compact();
    a.eq(bs0.count, 0, "count === 0 after clearing all");
    a.eq(bs0.mmapStats().liveParts, 0, "liveParts === 0 after compact");
    a.ok(bs0.mmapStats().residentBytes < res0Before, "residentBytes dropped after compacting to 0");
    // Re-allocate into previously cleared space
    bs0.set(0 * bpp + 5);
    a.eq(bs0.get(0 * bpp + 42), false, "no stale bit after compact-to-0 reuse");
    a.eq(bs0.count, 1, "count === 1 after re-grow");
    bs0.close();

    // 2. Heap-mode (<64 KiB, 1 partition) compact -> promote -> anon compact
    const bsh = new M.BitSet({ partitionSize: partSize });
    bsh.set(100);
    a.eq(bsh.mmapStats().usingMmap, false, "starts in heap mode");
    bsh.clear(100);
    await bsh.compact();
    a.eq(bsh.count, 0, "heap compact to 0 ok");
    bsh.set(100);
    for (let blk = 1; blk < 8; blk++) bsh.set(blk * bpp + 77);
    a.eq(bsh.mmapStats().usingMmap, true, "promoted to anon mmap after heap compact");
    for (let blk = 1; blk < 7; blk++) bsh.clear(blk * bpp + 77);
    await bsh.compact();
    a.eq(bsh.count, 2, "2 bits survive after heap->anon promote + compact");
    a.eq(bsh.get(100) && bsh.get(7 * bpp + 77), true, "exact surviving bits");
    bsh.close();

    // 3. Alternating dense (set many bits across whole partition) + 16 cleared + 1 sparse single-bit
    const bsd = new M.BitSet({ partitionSize: partSize });
    // Dense partition 0: every 64th bit across entire 64 KiB payload (8184 bits touching every OS page)
    let denseCount = 0;
    for (let i = 0; i < bpp; i += 64) {
        bsd.set(i);
        denseCount++;
    }
    for (let blk = 1; blk <= 16; blk++) bsd.set(blk * bpp + 3);
    bsd.set(17 * bpp + bpp - 8); // Last page of partition 17
    const resDenseBefore = bsd.mmapStats().residentBytes;
    for (let blk = 1; blk <= 16; blk++) bsd.clear(blk * bpp + 3);
    await bsd.compact();
    const resDenseAfter = bsd.mmapStats().residentBytes;
    a.ok(resDenseAfter < resDenseBefore, `dense+sparse compact shrinks RSS (${resDenseAfter} < ${resDenseBefore})`);
    a.eq(bsd.count, denseCount + 1, "dense + sparse(1) count exact");
    a.eq(bsd.get(0) && bsd.get(bpp - 64) && bsd.get(17 * bpp + bpp - 8), true, "dense & sparse tail bits intact");
    a.eq(bsd.get(1) || bsd.get(17 * bpp + 0), false, "zero bits stayed zero");
    bsd.close();

    // 4. Multi-slab (>64 MiB logical, 2 slabs via 32 MiB partitionSize) sparse in-memory compact
    const bigP = 32 * 1024 * 1024; // 32 MiB -> 2 partitions per 64 MiB slab, 4 partitions = 2 slabs < 2^30 bits
    const bigBpp = (bigP - 64) * 8;
    const bsm = new M.BitSet({ partitionSize: bigP });
    bsm.set(0 * bigBpp + 9);
    bsm.set(1 * bigBpp + 19);
    bsm.set(2 * bigBpp + 29);
    bsm.set(3 * bigBpp + 39);
    a.eq(bsm.mmapStats().slabCount, 2, "2 slabs allocated at 32 MiB partitionSize (4 parts)");
    bsm.clear(1 * bigBpp + 19);
    bsm.clear(2 * bigBpp + 29);
    await bsm.compact();
    a.eq(bsm.count, 2, "multi-slab surviving count === 2");
    a.eq(bsm.get(0 * bigBpp + 9) && bsm.get(3 * bigBpp + 39), true, "multi-slab bits intact");
    a.ok(bsm.mmapStats().residentBytes < 4 * 1024 * 1024, "multi-slab 32MiB BitSet stays sparse (<4 MiB RSS)");
    bsm.close();
});

await t.run();

// covers: contract dyna:mmapds.* -- Wave 0 v2 partitioned meta.mds, 64KiB-64MiB data parts, 16KiB-16MiB meta parts,
// A/B superblock recovery, CLOCK partition eviction, pure-JSON contract, and P1-P10 sequential/random parametric matrix.
import { suite } from "../lib/kit.js";
import * as rawMmapds from "dyna:mmapds";
import * as D from "dyna:docdb";
import * as F from "dyna:file";
import { initMmapdsMode } from "./mode_helper.js";
import {
    SAN, sanScale,
    PAYLOAD_EDGE_SIZES, PARTITION_SIZE_MATRIX, META_PARTITION_SIZE_MATRIX, SCALE_SWEEP,
    makeStorageRng, makePayload, makeBinaryPayload,
    genSeqAsc, genSeqDesc, genRandPerm, genZipfIndices,
    genHitMissQueries, genUpdatePlan, genYcsbWorkload, genSharedPrefixKeys,
    cloneStoreDir, readMetaABSlots, corruptMetaSlot, corruptBothMetaSlots,
} from "../lib/storage_param_kit.js";

const { Path } = F;
const { mmapds: M, mode, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "storage_v2_param");

const t = suite(`mmapds-storage-v2-parametric (${mode})`);
const tmpRoot = F.makeTempDir(`dyna-mds-v2-param-${mode}-`);
let seq = 0;
const mkDir = (tag) => new Path(`${tmpRoot}/${tag}_${seq++}`);

t.after(() => {
    F.removeAll(tmpRoot);
    cleanup();
});

// ============================================================================
// 1. Exported constants + Pure-JSON & implicit disk/memory contract (all 47 classes)
// ============================================================================
t.test("v2 constants and pure-JSON instantiation contract across all 46 mmapds classes + DocDB", async (a) => {
    a.eq(rawMmapds.MIN_PARTITION_SIZE, 65536, "MIN_PARTITION_SIZE === 64 KiB");
    a.eq(rawMmapds.DEFAULT_PARTITION_SIZE, 65536, "DEFAULT_PARTITION_SIZE === 64 KiB");
    a.eq(rawMmapds.MAX_PARTITION_SIZE, 67108864, "MAX_PARTITION_SIZE === 64 MiB");
    a.eq(rawMmapds.MIN_META_PARTITION_SIZE, 16384, "MIN_META_PARTITION_SIZE === 16 KiB");
    a.eq(rawMmapds.DEFAULT_META_PARTITION_SIZE, 16384, "DEFAULT_META_PARTITION_SIZE === 16 KiB");
    a.eq(rawMmapds.MAX_META_PARTITION_SIZE, 16777216, "MAX_META_PARTITION_SIZE === 16 MiB");
    a.eq(rawMmapds.SLAB_SIZE, 67108864, "SLAB_SIZE === 64 MiB");

    const factories = [
        ["BTree", () => ({}), (o) => new rawMmapds.BTree(o), "mmapStats"],
        ["BloomFilter", () => ({ bits: 1024 }), (o) => new rawMmapds.BloomFilter(o), "mmapStats"],
        ["CountMinSketch", () => ({ width: 64 }), (o) => new rawMmapds.CountMinSketch(o), "mmapStats"],
        ["HyperLogLog", () => ({ precision: 10 }), (o) => new rawMmapds.HyperLogLog(o), "mmapStats"],
        ["CuckooFilter", () => ({ capacity: 64 }), (o) => new rawMmapds.CuckooFilter(o), "mmapStats"],
        ["BitSet", () => ({ size: 64 }), (o) => new rawMmapds.BitSet(o), "mmapStats"],
        ["Fenwick", () => ({ size: 8 }), (o) => new rawMmapds.Fenwick(o), "mmapStats"],
        ["SegTree", () => ({ size: 8 }), (o) => new rawMmapds.SegTree(o), "mmapStats"],
        ["UnionFind", () => ({ size: 8 }), (o) => new rawMmapds.UnionFind(o), "mmapStats"],
        ["CSRGraph", () => ({ nodes: 2, edges: [[0, 1]] }), (o) => new rawMmapds.CSRGraph(o), "mmapStats"],
        ["KDTree", () => ({ points: [[0, 0], [1, 1]] }), (o) => new rawMmapds.KDTree(o), "mmapStats"],
        ["BKDTree", () => ({ values: [1, 2, 3] }), (o) => new rawMmapds.BKDTree(o), "mmapStats"],
        ["SuffixArray", () => ({ text: "banana" }), (o) => new rawMmapds.SuffixArray(o), "mmapStats"],
        ["RStarTree", () => ({ dims: 2 }), (o) => new rawMmapds.RStarTree(o), "mmapStats"],
        ["RangeSet", () => ({}), (o) => new rawMmapds.RangeSet(o), "mmapStats"],
        ["TDigest", () => ({ compression: 50 }), (o) => new rawMmapds.TDigest(o), "mmapStats"],
        ["RoaringBitmap", () => ({}), (o) => new rawMmapds.RoaringBitmap(o), "mmapStats"],
        ["Interner", () => ({}), (o) => new rawMmapds.Interner(o), "mmapStats"],
        ["Trie", () => ({}), (o) => new rawMmapds.Trie(o), "mmapStats"],
        ["PatriciaTrie", () => ({}), (o) => new rawMmapds.PatriciaTrie(o), "mmapStats"],
        ["XArray", () => ({}), (o) => new rawMmapds.XArray(o), "mmapStats"],
        ["InvertedIndex", () => ({}), (o) => new rawMmapds.InvertedIndex(o), "mmapStats"],
        ["Graph", () => ({}), (o) => new rawMmapds.Graph(o), "mmapStats"],
        ["LRU", () => ({ capacity: 16 }), (o) => new rawMmapds.LRU(o), "storeStats"],
        ["Multiset", () => ({}), (o) => new rawMmapds.Multiset(o), "stats"],
        ["Multimap", () => ({}), (o) => new rawMmapds.Multimap(o), "stats"],
        ["BiMap", () => ({}), (o) => new rawMmapds.BiMap(o), "stats"],
        ["Table", () => ({}), (o) => new rawMmapds.Table(o), "stats"],
        ["ConsistentHash", () => ({}), (o) => new rawMmapds.ConsistentHash(o), "stats"],
        ["TopK", () => ({ k: 8 }), (o) => new rawMmapds.TopK(o), "stats"],
        ["Deque", () => ({}), (o) => new rawMmapds.Deque(o), "stats"],
        ["RingBuffer", () => ({ capacity: 8 }), (o) => new rawMmapds.RingBuffer(o), "stats"],
        ["List", () => ({}), (o) => new rawMmapds.List(o), "stats"],
        ["Heap", () => ({}), (o) => new rawMmapds.Heap(o), "stats"],
        ["MinMaxHeap", () => ({}), (o) => new rawMmapds.MinMaxHeap(o), "stats"],
        ["IndexedHeap", () => ({}), (o) => new rawMmapds.IndexedHeap(o), "stats"],
        ["SortedSet", () => ({}), (o) => new rawMmapds.SortedSet(o), "stats"],
        ["SortedMap", () => ({}), (o) => new rawMmapds.SortedMap(o), "stats"],
        ["RBTree", () => ({}), (o) => new rawMmapds.RBTree(o), "stats"],
        ["WBTree", () => ({}), (o) => new rawMmapds.WBTree(o), "stats"],
        ["SkipList", () => ({}), (o) => new rawMmapds.SkipList(o), "stats"],
        ["OrderedMap", () => ({}), (o) => new rawMmapds.OrderedMap(o), "stats"],
        ["RangeMap", () => ({}), (o) => new rawMmapds.RangeMap(o), "stats"],
        ["IntervalTree", () => ({}), (o) => new rawMmapds.IntervalTree(o), "stats"],
        ["ZSet", () => ({}), (o) => new rawMmapds.ZSet(o), "stats"],
        ["SyntaxTree", () => ({ columns: { parent: new Uint32Array([0xffffffff]), kind: new Uint16Array([0]) }, kinds: ["Root"] }),
            (o) => new rawMmapds.SyntaxTree(o), "mmapStats"],
    ];
    a.eq(factories.length, 46, "all 46 mmapds classes covered");

    for (const [name, baseOpts, make, statsFn] of factories) {
        const Cls = rawMmapds[name];
        // Memory mode (path omitted)
        const memInst = make({ ...baseOpts(), partitionSize: 65536, metaPartitionSize: 16384 });
        const ms = memInst[statsFn]();
        a.eq(ms.isDisk, false, `${name} omitted path => implicit memory`);
        a.eq(ms.partitionSize, 65536, `${name} partitionSize=64KiB`);
        a.eq(ms.metaPartitionSize, 16384, `${name} metaPartitionSize=16KiB`);
        memInst.close();

        // Disk mode (path provided implicitly activates disk) + pure-JSON open({ path })
        const dir = mkDir(`implicit_${name}`);
        const diskInst = make({ ...baseOpts(), path: dir, partitionSize: 65536, metaPartitionSize: 32768 });
        const ds = diskInst[statsFn]();
        a.eq(ds.isDisk, true, `${name} path => implicit disk`);
        a.eq(ds.metaPartitionSize, 32768, `${name} metaPartitionSize=32KiB`);
        await diskInst.persist();
        a.eq(await diskInst.verify(), true, `${name} disk verify`);
        diskInst.close();

        const reopened = Cls.open({ path: dir, readOnly: true });
        a.eq(reopened[statsFn]().metaPartitionSize, 32768, `${name} reopened metaPartitionSize=32KiB`);
        reopened.close();

        // Reject positional args, non-objects, and readOnly on constructors
        a.throws(() => new Cls(42), TypeError, `${name}(42) rejected`);
        a.throws(() => new Cls("bad"), TypeError, `${name}("bad") rejected`);
        a.throws(() => new Cls([]), TypeError, `${name}([]) rejected`);
        a.throws(() => new Cls(baseOpts(), {}), TypeError, `${name} 2 args rejected`);
        a.throws(() => new Cls({ ...baseOpts(), path: mkDir(`ro_ctor_${name}`), readOnly: true }), TypeError,
            `${name}({ readOnly: true }) rejected on constructor`);
        a.throws(() => Cls.open(dir), TypeError, `${name}.open(path) positional rejected`);
        a.throws(() => Cls.open({ path: dir }, {}), TypeError, `${name}.open 2 args rejected`);
    }

    // Per-class strict option allowlists + static factories (Fenwick.from, SegTree.from, SyntaxTree.fromParents/clone)
    a.throws(() => new rawMmapds.BTree({ bits: 64 }), TypeError, "BTree rejects BloomFilter's bits option");
    a.throws(() => new rawMmapds.BloomFilter({ bits: 64, width: 16 }), TypeError, "BloomFilter rejects CMS width");
    a.throws(() => new rawMmapds.LRU({ capacity: 8, dims: 2 }), TypeError, "LRU rejects spatial dims");
    a.throws(() => new rawMmapds.SortedMap({ keys: "string" }), TypeError, "SortedMap rejects RBTree keys");
    a.throws(() => rawMmapds.Fenwick.from([1, 2, 3]), TypeError, "Fenwick.from positional rejected");
    a.throws(() => rawMmapds.Fenwick.from({ values: [1, 2], readOnly: true }), TypeError, "Fenwick.from readOnly rejected");
    const fwFrom = rawMmapds.Fenwick.from({ values: [1, 2, 3], partitionSize: 65536, metaPartitionSize: 32768 });
    a.eq(fwFrom.prefixSum(2), 6, "Fenwick.from pure-JSON ok");
    a.eq(fwFrom.mmapStats().metaPartitionSize, 32768, "Fenwick.from metaPartitionSize");
    fwFrom.close();
    a.throws(() => rawMmapds.SegTree.from([1, 2, 3]), TypeError, "SegTree.from positional rejected");
    const sgFrom = rawMmapds.SegTree.from({ values: [3, 1, 4], op: "min", metaPartitionSize: 32768 });
    a.eq(sgFrom.rangeQuery(0, 2), 1, "SegTree.from pure-JSON ok");
    sgFrom.close();
    a.throws(() => rawMmapds.SyntaxTree.fromParents({ parent: new Uint32Array([0xffffffff]), kind: new Uint16Array([0]) }),
        TypeError, "SyntaxTree.fromParents missing columns/kinds rejected");
    const astFp = rawMmapds.SyntaxTree.fromParents({
        columns: { parent: new Uint32Array([0xffffffff]), kind: new Uint16Array([0]) },
        kinds: ["Root"],
        metaPartitionSize: 32768,
    });
    a.throws(() => astFp.clone({ readOnly: true }), TypeError, "SyntaxTree.clone readOnly rejected");
    const astCp = await astFp.clone({ partitionSize: 65536, metaPartitionSize: 16384 });
    a.eq(astCp.mmapStats().metaPartitionSize, 16384, "SyntaxTree.clone metaPartitionSize");
    astCp.close();
    astFp.close();

    // Invalid metaPartitionSize & hostile getter validation
    for (const badMps of [0, -1, 8192, 24576, 33554432, NaN, Infinity, 16384.5, "16384"]) {
        a.throws(() => new rawMmapds.BTree({ metaPartitionSize: badMps }), RangeError, `invalid metaPartitionSize=${badMps}`);
    }
    const hostileOpts = {};
    Object.defineProperty(hostileOpts, "metaPartitionSize", { enumerable: true, get() { throw new Error("boom_mps"); } });
    a.throws(() => new rawMmapds.BTree(hostileOpts), /boom_mps/, "hostile metaPartitionSize getter propagates");

    // metaPartitionSize & partitionSize mismatch on open()
    const mmDir = mkDir("open_mismatch");
    const mmBt = new rawMmapds.BTree({ path: mmDir, partitionSize: 65536, metaPartitionSize: 32768 });
    mmBt.set(1, "v");
    await mmBt.persist();
    mmBt.close();
    a.throws(() => rawMmapds.BTree.open({ path: mmDir, metaPartitionSize: 16384 }), TypeError, "open metaPartitionSize mismatch");
    a.throws(() => rawMmapds.BTree.open({ path: mmDir, partitionSize: 131072 }), TypeError, "open partitionSize mismatch");
    const mmOk = rawMmapds.BTree.open({ path: mmDir, partitionSize: 65536, metaPartitionSize: 32768, readOnly: true });
    a.eq(mmOk.get(1), "v", "open matching partitionSize+metaPartitionSize ok");
    mmOk.close();

    // DocDB Database implicit disk/memory + metaPartitionSize + strict JSON
    const dbMem = new D.Database({ name: "v2_mem", partitionSize: 65536, metaPartitionSize: 32768 });
    dbMem.collection("items").insertOne({ _id: 1, v: "ok" });
    a.eq(dbMem.collection("items").findOne({ _id: 1 }).v, "ok", "DocDB mem ok");
    dbMem.close();

    const dbDir = mkDir("docdb_v2_disk");
    const dbDisk = new D.Database({ name: "v2_disk", path: dbDir, partitionSize: 65536, metaPartitionSize: 32768 });
    dbDisk.collection("items").insertOne({ _id: 1, v: "persisted" });
    await dbDisk.persist();
    dbDisk.close();
    const dbRo = D.Database.open({ path: dbDir, readOnly: true });
    a.eq(dbRo.collection("items").findOne({ _id: 1 }).v, "persisted", "DocDB reopened ok");
    dbRo.close();

    a.throws(() => new D.Database("flat"), TypeError, "Database flat name rejected");
    a.throws(() => D.Database.open(dbDir), TypeError, "Database.open flat path rejected");
});

// ============================================================================
// 2. PartitionSize x MetaPartitionSize matrix + 64 MiB & 16 MiB max edges
// ============================================================================
t.test("Swept data partitionSize x metaPartitionSize matrix + 64MiB/16MiB demand-paged max edges", async (a) => {
    for (const ps of PARTITION_SIZE_MATRIX) {
        for (const mps of META_PARTITION_SIZE_MATRIX) {
            const dir = mkDir(`mat_${ps}_${mps}`);
            const opts = isDisk ? { path: dir, partitionSize: ps, metaPartitionSize: mps }
                : { partitionSize: ps, metaPartitionSize: mps };
            const bt = new M.BTree(opts);
            const st0 = bt.mmapStats();
            a.eq(st0.partitionSize, ps, `BTree ps=${ps}`);
            a.eq(st0.metaPartitionSize, mps, `BTree mps=${mps}`);
            const n = sanScale(200, 80);
            for (let i = 0; i < n; i++) bt.set(i * 3, makePayload(64 + (i % 128), `v${i}`));
            a.eq(bt.size, n, `BTree size ps=${ps} mps=${mps}`);
            await bt.persist();
            a.eq(await bt.verify(), true, `BTree verify ps=${ps} mps=${mps}`);
            bt.close();
            if (isDisk) {
                const re = rawMmapds.BTree.open({ path: dir, readOnly: true });
                a.eq(re.size, n, `BTree reopen size ps=${ps} mps=${mps}`);
                a.eq(re.mmapStats().partitionSize, ps, `reopen ps=${ps}`);
                a.eq(re.mmapStats().metaPartitionSize, mps, `reopen mps=${mps}`);
                a.eq(re.get(0), makePayload(64, "v0"), `reopen key 0 ps=${ps} mps=${mps}`);
                a.eq(await re.verify(), true, `reopen verify ps=${ps} mps=${mps}`);
                re.close();
            }
        }
    }

    // Demand-paged max edges: 64 MiB data partition + 16 MiB meta partition
    const maxDir = mkDir("max_64m_16m");
    const maxOpts = isDisk
        ? { path: maxDir, partitionSize: 67108864, metaPartitionSize: 16777216 }
        : { partitionSize: 67108864, metaPartitionSize: 16777216 };
    const bigBt = new M.BTree(maxOpts);
    for (let i = 0; i < 64; i++) bigBt.set(i, `sparse64m_${i}`);
    await bigBt.persist({ full: false });
    const bigSt = bigBt.mmapStats();
    a.eq(bigSt.partitionSize, 67108864, "64 MiB data partitionSize");
    a.eq(bigSt.metaPartitionSize, 16777216, "16 MiB metaPartitionSize");
    a.ok(bigSt.residentBytes < 8 * 1024 * 1024,
        `64MiB/16MiB demand-paged sparse residentBytes=${bigSt.residentBytes} << 64 MiB`);
    await bigBt.evictCold();
    a.eq(await bigBt.verify(), true, "64MiB/16MiB demand-paged verify");
    bigBt.close();
    if (isDisk) {
        const reMax = rawMmapds.BTree.open({ path: maxDir, readOnly: true });
        a.eq(reMax.size, 64, "64MiB/16MiB reopen size");
        a.eq(reMax.get(63), "sparse64m_63", "64MiB/16MiB reopen value");
        a.eq(await reMax.verify(), true, "64MiB/16MiB reopen verify");
        reMax.close();
    }
});

// ============================================================================
// 3. Multi-block meta.mds growth (>256 data partitions at metaPartitionSize=16KiB)
// ============================================================================
t.test("Multi-block partitioned meta.mds growth (>260 data parts at 16KiB metaPartitionSize)", async (a) => {
    const dir = mkDir("meta_multiblk");
    // 260+ data partitions x 64 KiB = ~17 MiB -> exceeds 1 meta part of 16 KiB (256 part_entries/block)!
    const nPartsTarget = sanScale(280, 270);
    const opts = isDisk
        ? { path: dir, partitionSize: 65536, metaPartitionSize: 16384, maxResidentBytes: 2 * 1024 * 1024 }
        : { partitionSize: 65536, metaPartitionSize: 16384, maxResidentBytes: 2 * 1024 * 1024 };
    const bt = new M.BTree(opts);
    // Each 40 KiB payload forces a fresh blob partition -> guaranteed > 270 data partitions!
    const blobBody = "M".repeat(40000);
    for (let i = 0; i < nPartsTarget; i++) {
        bt.set(i, `${i}:${blobBody}`);
    }
    const st = bt.mmapStats();
    a.ok(st.partCount >= 260, `partCount=${st.partCount} >= 260 forces multi-block MDS_MBLK_PART`);
    a.ok(st.metaPartCount >= 4, `metaPartCount=${st.metaPartCount} >= 4 blocks`);
    a.eq(st.mappedSlabs, st.slabCount, `virtual-map retention: mappedSlabs=${st.mappedSlabs} === slabCount=${st.slabCount}`);
    if (isDisk) {
        a.ok(st.bgHints > 0, `CLOCK partition eviction triggered (bgHints=${st.bgHints})`);
    }
    await bt.persist();
    // Single-key update -> dirty-only persist (must touch only 1-2 meta blocks & 1 data part!)
    bt.set(nPartsTarget - 1, `updated_last:${blobBody}`);
    await bt.persist();
    a.eq(await bt.verify(), true, "multi-block meta.mds verify");
    bt.close();

    if (isDisk) {
        const re = rawMmapds.BTree.open({ path: dir, readOnly: true, maxResidentBytes: 2 * 1024 * 1024 });
        a.eq(re.size, nPartsTarget, "multi-block meta reopen size");
        a.eq(re.get(0), `0:${blobBody}`, "multi-block meta reopen first");
        a.eq(re.get(150), `150:${blobBody}`, "multi-block meta reopen mid");
        a.eq(re.get(nPartsTarget - 1), `updated_last:${blobBody}`, "multi-block meta reopen updated last");
        a.eq(await re.verify(), true, "multi-block meta reopen verify");
        re.close();
    }
});

// ============================================================================
// 4. P1, P2, P3, P5, P6, P7, P8 across BTree, OrderedMap, Table, XArray vs Oracle
// ============================================================================
t.test("P1-P3 (seq asc/desc/rand perm), P5 (scans), P6 (hit/miss), P7 (grow/shrink/edge payloads), P8 (delete+compact)", async (a) => {
    const N = sanScale(1200, 400);

    // --- BTree: P1 asc, P2 desc, P3 rand perm, P5 paginated scan, P6 hit/miss, P7 edge payloads, P8 churn ---
    for (const [label, gen] of [["P1_asc", genSeqAsc], ["P2_desc", genSeqDesc], ["P3_rand", genRandPerm]]) {
        const dir = mkDir(`bt_${label}`);
        const bt = new M.BTree(isDisk ? { path: dir, partitionSize: 65536, metaPartitionSize: 16384 } : { partitionSize: 65536 });
        const oracle = new Map();
        const order = gen(N, 0x1001);
        for (let i = 0; i < order.length; i++) {
            const k = order[i];
            const sz = PAYLOAD_EDGE_SIZES[i % (PAYLOAD_EDGE_SIZES.length - 2)]; // 0..8192B
            const v = makePayload(sz, `${label}_${k}`);
            bt.set(k, v);
            oracle.set(k, v);
        }
        a.eq(bt.size, N, `BTree ${label} size`);
        a.eq(bt.first()[0], 0, `BTree ${label} first=0`);
        a.eq(bt.last()[0], N - 1, `BTree ${label} last=${N - 1}`);

        // P5: paginated scan with limit=7 across whole range
        const scanned = [];
        let cursor;
        for (let guard = 0; guard < N + 5; guard++) {
            const pg = await bt.scan(0, N - 1, cursor === undefined ? { limit: 7 } : { after: cursor, limit: 7 });
            for (const [k, v] of pg.items) {
                a.eq(v, oracle.get(k), `BTree ${label} scan val k=${k}`);
                scanned.push(k);
            }
            if (pg.done) break;
            cursor = pg.nextCursor;
        }
        a.eq(scanned.length, N, `BTree ${label} P5 paginated scan total`);

        // P6: 100% hit, 50/50 hit-miss, 100% miss
        for (const mix of ["100-hit", "50/50", "100-miss"]) {
            const q = genHitMissQueries(N, 200, mix, 0x6001);
            for (let i = 0; i < q.keys.length; i++) {
                const got = bt.get(q.keys[i]);
                if (q.expectedHit[i]) a.eq(got, oracle.get(q.keys[i]), `BTree ${label} P6 ${mix} hit`);
                else a.eq(got, undefined, `BTree ${label} P6 ${mix} miss`);
            }
        }

        // P7: update plan (same-size, grow 32B->8KiB, shrink 8KiB->14B, inline<->blob flips)
        const upd = genUpdatePlan(N, sanScale(300, 120), 0x7001);
        for (const u of upd) {
            const v = makePayload(u.size, `u${u.seq}`);
            bt.set(u.key, v);
            oracle.set(u.key, v);
        }
        for (const [k, v] of oracle) {
            a.eq(bt.get(k), v, `BTree ${label} P7 post-update k=${k}`);
        }

        // P8: 3 repeated waves of 50% random delete -> compact -> reinsert
        const rng = makeStorageRng(0x8001);
        for (let wave = 0; wave < 3; wave++) {
            const keys = Array.from(oracle.keys());
            rng.shuffle(keys);
            const half = keys.length >> 1;
            for (let i = 0; i < half; i++) {
                a.eq(bt.delete(keys[i]), true, `BTree ${label} P8 wave${wave} del`);
                oracle.delete(keys[i]);
            }
            await bt.compact();
            a.eq(bt.size, oracle.size, `BTree ${label} P8 wave${wave} size after compact`);
            a.eq(await bt.verify(), true, `BTree ${label} P8 wave${wave} verify`);
            for (let i = 0; i < half; i++) {
                const v = makePayload(64 + (i % 512), `rw${wave}_${i}`);
                bt.set(keys[i], v);
                oracle.set(keys[i], v);
            }
        }
        await bt.persist();
        a.eq(await bt.verify(), true, `BTree ${label} final verify`);
        bt.close();
    }

    // --- OrderedMap: P1-P3 + P7 edge sizes (incl 65500/65600B multi-chunk) + P10 shared 512B prefix + NUL ---
    {
        const om = new M.OrderedMap(isDisk ? { path: mkDir("om_p10"), partitionSize: 65536 } : { partitionSize: 65536 });
        const prefKeys = genSharedPrefixKeys(sanScale(250, 100), 512, true);
        const oracle = new Map();
        const perm = genRandPerm(prefKeys.length, 0x4242);
        for (let i = 0; i < perm.length; i++) {
            const k = prefKeys[perm[i]];
            const sz = PAYLOAD_EDGE_SIZES[i % PAYLOAD_EDGE_SIZES.length];
            const v = (i & 1) ? makePayload(sz, `om${i}`) : makeBinaryPayload(sz, i + 1);
            om.set(k, v);
            oracle.set(k, v);
        }
        a.eq(om.size, prefKeys.length, "OrderedMap P10 shared-prefix+NUL size");
        const firstHit = om.prefix(prefKeys[0].slice(0, 512));
        a.eq(firstHit.length, prefKeys.length, "OrderedMap P10 shared 512B prefix matches all");
        for (const [k, exp] of oracle) {
            const got = om.get(k);
            if (exp instanceof Uint8Array) {
                a.ok(got instanceof Uint8Array && got.length === exp.length, `OrderedMap binary len`);
                if (exp.length > 0) a.eq(got[exp.length - 1], exp[exp.length - 1], "OrderedMap binary tail");
            } else {
                a.eq(got, exp, "OrderedMap string exact");
            }
        }
        await om.compact();
        await om.persist();
        a.eq(await om.verify(), true, "OrderedMap P10 verify");
        om.close();
    }

    // --- Table & XArray: P3 random + P7 grow/shrink + P8 delete/compact ---
    {
        const tbl = new M.Table(isDisk ? { path: mkDir("tbl_p8"), partitionSize: 65536 } : { partitionSize: 65536 });
        const xa = new M.XArray(isDisk ? { path: mkDir("xa_p8"), partitionSize: 65536 } : { partitionSize: 65536 });
        const perm = genRandPerm(sanScale(200, 80), 0x5555);
        for (const i of perm) {
            tbl.put(`r${i % 20}`, `c${i}`, makePayload(16 + (i % 256), `t${i}`));
            xa.set(BigInt(i) * 997n, makePayload(16 + (i % 128), `x${i}`));
        }
        for (let i = 0; i < perm.length; i += 2) {
            a.eq(tbl.delete(`r${perm[i] % 20}`, `c${perm[i]}`), true, "Table delete");
            a.eq(xa.delete(BigInt(perm[i]) * 997n), true, "XArray delete");
        }
        await tbl.compact();
        await xa.compact();
        await tbl.persist();
        await xa.persist();
        a.eq(await tbl.verify(), true, "Table P8 verify");
        a.eq(await xa.verify(), true, "XArray P8 verify");
        tbl.close();
        xa.close();
    }
});

// ============================================================================
// 5. P4 Zipfian Hot-Set under Tight maxResidentBytes + P9 YCSB-A/B/D/E Mix
// ============================================================================
t.test("P4 Zipfian skewed hot-set under tight maxResidentBytes + P9 YCSB A/B/D/E mixed workloads", async (a) => {
    const nKeys = sanScale(1500, 500);
    const nOps = sanScale(2000, 600);
    const dir = mkDir("p4_p9_bt");
    const bt = new M.BTree(isDisk
        ? { path: dir, partitionSize: 65536, metaPartitionSize: 16384, maxResidentBytes: 262144 }
        : { partitionSize: 65536, metaPartitionSize: 16384, maxResidentBytes: 262144 });
    const oracle = new Map();
    const pad = "Z".repeat(1500);
    for (let i = 0; i < nKeys; i++) {
        const v = `${i}:${pad}`;
        bt.set(i, v);
        oracle.set(i, v);
    }
    await bt.persist();
    await bt.evictCold();

    // P4: Zipfian alpha=0.99 hot-set reads + updates under tight 256 KiB resident cap
    const zIdx = genZipfIndices(nKeys, nOps, 0.99, 0x4444);
    for (let i = 0; i < zIdx.length; i++) {
        const k = zIdx[i];
        if ((i & 7) === 0) {
            const nv = `z${i}:${pad}`;
            bt.set(k, nv);
            oracle.set(k, nv);
        } else {
            a.eq(bt.get(k), oracle.get(k), `P4 Zipf read k=${k}`);
        }
    }
    const stP4 = bt.mmapStats();
    a.eq(stP4.mappedSlabs, stP4.slabCount, "P4 virtual-map retention holds");

    // P9: YCSB A (50R/50W), B (95R/5W), D (read-latest), E (95% range / 5% insert)
    for (const profile of ["A", "B", "D", "E"]) {
        const w = genYcsbWorkload(profile, oracle.size, sanScale(400, 150), 0x9000 + profile.charCodeAt(0));
        for (const step of w) {
            if (step.op === "read") {
                a.eq(bt.get(step.key), oracle.get(step.key), `YCSB-${profile} read k=${step.key}`);
            } else if (step.op === "write" || step.op === "insert") {
                const v = `y${profile}_${step.seq}_${step.key}`;
                bt.set(step.key, v);
                oracle.set(step.key, v);
            } else if (step.op === "scan") {
                const pg = await bt.scan(step.lo, step.hi, { limit: step.limit });
                for (const [k, v] of pg.items) {
                    a.eq(v, oracle.get(k), `YCSB-E scan val k=${k}`);
                }
            }
        }
    }

    // Concurrent Promise.all reads + persist + compact
    const [s1, s2, pRes] = await Promise.all([
        bt.scan(0, 100, { limit: 50 }),
        bt.getMany([0, 1, 2, 10, 50]),
        bt.persist(),
    ]);
    a.eq(s1.items.length, 50, "P9 concurrent scan");
    a.eq(s2[0], oracle.get(0), "P9 concurrent getMany[0]");
    void pRes;
    a.eq(await bt.verify(), true, "P4+P9 final verify");
    bt.close();
});

// ============================================================================
// 6. Scale sweep edges (0, 1, 2, 15, 16, 17, 127, 128, 255) across diverse families
// ============================================================================
t.test("Scale sweep edges across RoaringBitmap, XArray, LRU, ZSet, RangeMap, IntervalTree, Deque, Heap", async (a) => {
    for (const n of SCALE_SWEEP.slice(0, SAN ? 7 : SCALE_SWEEP.length)) {
        const rb = new M.RoaringBitmap({ partitionSize: 65536 });
        const xa = new M.XArray({ partitionSize: 65536 });
        const zs = new M.ZSet({ partitionSize: 65536 });
        const hp = new M.Heap({ partitionSize: 65536 });
        const lru = new M.LRU({ capacity: Math.max(n, 4), partitionSize: 65536 });
        const rmap = new M.RangeMap({ partitionSize: 65536 });
        const ivt = new M.IntervalTree({ partitionSize: 65536 });
        const dq = new M.Deque({ partitionSize: 65536 });
        for (let i = 0; i < n; i++) {
            rb.add(i * 65537); // sparse across containers!
            xa.set(BigInt(i) * 1000003n, `xa_${i}`);
            if ((i & 1) === 0) xa.mark(BigInt(i) * 1000003n, 1, true);
            zs.add(`m_${i}`, (n - i) * 0.5);
            hp.push(n - i);
            lru.put(`lk_${i}`, i);
            rmap.put(i * 10, i * 10 + 5, `rm_${i}`);
            ivt.insert(i * 10, i * 10 + 7, `iv_${i}`);
            dq.pushBack(i);
        }
        a.eq(rb.size, n, `Roaring scale n=${n}`);
        a.eq(xa.size, n, `XArray scale n=${n}`);
        a.eq(zs.size, n, `ZSet scale n=${n}`);
        a.eq(hp.size, n, `Heap scale n=${n}`);
        a.eq(lru.size, n, `LRU scale n=${n}`);
        a.eq(rmap.size, n, `RangeMap scale n=${n}`);
        a.eq(ivt.size, n, `IntervalTree scale n=${n}`);
        a.eq(dq.length, n, `Deque scale n=${n}`);
        if (n > 0) {
            a.eq(rb.min(), 0, `Roaring min n=${n}`);
            a.eq(hp.peek(), 1, `Heap peek n=${n}`);
            a.eq(zs.at(0)[0], `m_${n - 1}`, `ZSet min score n=${n}`);
            a.eq(lru.get("lk_0"), 0, `LRU get n=${n}`);
            a.eq(rmap.get(2), "rm_0", `RangeMap get n=${n}`);
            a.eq(dq.get(0), 0, `Deque get n=${n}`);
        }
        a.eq(await rb.verify(), true, `Roaring verify n=${n}`);
        a.eq(await xa.verify(), true, `XArray verify n=${n}`);
        a.eq(await zs.verify(), true, `ZSet verify n=${n}`);
        a.eq(await hp.verify(), true, `Heap verify n=${n}`);
        a.eq(await lru.verify(), true, `LRU verify n=${n}`);
        a.eq(await rmap.verify(), true, `RangeMap verify n=${n}`);
        a.eq(await ivt.verify(), true, `IntervalTree verify n=${n}`);
        a.eq(await dq.verify(), true, `Deque verify n=${n}`);
        rb.close();
        xa.close();
        zs.close();
        hp.close();
        lru.close();
        rmap.close();
        ivt.close();
        dq.close();
    }
});

// ============================================================================
// 7. P10 No-WAL Dual-Slot A/B Superblock Torn-Meta Recovery & Fail-Closed Proof
// ============================================================================
t.test("P10 No-WAL dual-slot A/B superblock recovery on single-slot corruption & fail-closed on double corruption", async (a) => {
    const srcDir = mkDir("ab_src");
    const bt = new rawMmapds.BTree({ path: srcDir, partitionSize: 65536, metaPartitionSize: 16384 });
    for (let i = 0; i < 100; i++) bt.set(i, `gen1_val_${i}`);
    await bt.persist({ full: false });
    // Second persist advances clean_gen and writes the alternate A/B superblock slot
    for (let i = 0; i < 10; i++) bt.set(i, `gen2_val_${i}`);
    await bt.persist({ full: true });
    bt.close();

    const ab = readMetaABSlots(srcDir);
    a.ok(ab.gen0 > 0n && ab.gen1 > 0n && ab.gen0 !== ab.gen1,
        `Both A/B slots populated with distinct clean_gen (gen0=${ab.gen0}, gen1=${ab.gen1})`);

    // 7a. Corrupt ONLY stale slot -> open() MUST succeed cleanly with latest gen2 data!
    const dStale = cloneStoreDir(srcDir, mkDir("ab_corrupt_stale"));
    corruptMetaSlot(dStale, ab.staleSlot, 24, 0xff);
    const reStale = rawMmapds.BTree.open({ path: dStale, readOnly: true });
    a.eq(reStale.size, 100, "A/B stale-slot corruption opens cleanly");
    a.eq(reStale.get(0), "gen2_val_0", "A/B stale-slot corruption keeps latest gen2 value");
    a.eq(await reStale.verify(), true, "A/B stale-slot corruption verify passes");
    reStale.close();

    // 7b. Corrupt ONLY active slot after in-place gen2 overwrite -> falls back to slot 0 (DIRTY tombstone or CRC mismatch) -> MUST fail closed
    const dActive = cloneStoreDir(srcDir, mkDir("ab_corrupt_active"));
    corruptMetaSlot(dActive, ab.activeSlot, 24, 0xff);
    a.throws(() => rawMmapds.BTree.open({ path: dActive, readOnly: true }), /corrupt|dirty/i,
        "A/B active-slot corruption after in-place overwrite MUST fail closed");

    // 7b-clean. Open clean store read-write and close without mutating -> A/B slots untouched (no spurious rewrite)
    const dClean = cloneStoreDir(srcDir, mkDir("ab_clean_close"));
    const abBefore = readMetaABSlots(dClean);
    const rwNoop = rawMmapds.BTree.open({ path: dClean });
    a.eq(rwNoop.get(0), "gen2_val_0", "clean reopen value");
    rwNoop.close();
    const abAfter = readMetaABSlots(dClean);
    a.eq(abAfter.gen0, abBefore.gen0, "clean close preserved slot 0 clean_gen");
    a.eq(abAfter.gen1, abBefore.gen1, "clean close preserved slot 1 clean_gen");

    // 7c. Corrupt BOTH slots -> MUST fail closed!
    const dBoth = cloneStoreDir(srcDir, mkDir("ab_corrupt_both"));
    corruptBothMetaSlots(dBoth, 24, 0xff);
    a.throws(() => rawMmapds.BTree.open({ path: dBoth }), /corrupt/i, "Both A/B slots corrupted MUST fail closed");

    // Sub-watermark CLOCK partition eviction proof (30 x 45KiB = ~1.4 MiB << 32 MiB dirty watermark, cap=256KiB)
    if (isDisk) {
        const clkDir = mkDir("clock_sub_wm");
        const cbt = new rawMmapds.BTree({ path: clkDir, partitionSize: 65536, metaPartitionSize: 16384, maxResidentBytes: 262144 });
        const pad45 = "C".repeat(45000);
        for (let i = 0; i < 30; i++) cbt.set(i, `${i}:${pad45}`);
        const cst = cbt.mmapStats();
        a.ok(cst.diskBytes < 8 * 1024 * 1024, `sub-watermark diskBytes=${cst.diskBytes} < 8 MiB`);
        a.ok(cst.bgHints > 0, `CLOCK eviction fired below 32 MiB dirty watermark (bgHints=${cst.bgHints})`);
        cbt.close();
    }

    // 7d. Corrupt inline block directory (offset 8192 + 4) + swapped valid directory entries -> MUST fail closed!
    const dDirCor = cloneStoreDir(srcDir, mkDir("ab_corrupt_dir"));
    const mb = F.readBytes(dDirCor.join("meta.mds"));
    mb[8192 + 4] ^= 0x80;
    F.writeFile(dDirCor.join("meta.mds"), mb);
    a.throws(() => rawMmapds.BTree.open({ path: dDirCor }), /corrupt/i, "Corrupted meta block directory MUST fail closed");

    const dDirSwap = cloneStoreDir(srcDir, mkDir("ab_swap_dir"));
    const mbs = F.readBytes(dDirSwap.join("meta.mds"));
    for (let k = 0; k < 16; k++) {
        const tmp = mbs[8192 + k];
        mbs[8192 + k] = mbs[8192 + 16 + k];
        mbs[8192 + 16 + k] = tmp;
    }
    F.writeFile(dDirSwap.join("meta.mds"), mbs);
    a.throws(() => rawMmapds.BTree.open({ path: dDirSwap }), /corrupt/i, "Swapped valid directory entries MUST fail dir_crc32c");

    // 7e. Multi-block idx.mds growth (>32 KiB at 16 KiB metaPartitionSize) + block-2 corruption fails closed
    const idxDir = mkDir("idx_multiblk");
    const rbIdx = new rawMmapds.RoaringBitmap({ path: idxDir, partitionSize: 65536, metaPartitionSize: 16384 });
    for (let i = 0; i < 2400; i++) rbIdx.add(i * 65536);
    await rbIdx.persist();
    a.ok(rbIdx.mmapStats().metaPartCount >= 5, "Roaring multi-block idx.mds created >= 5 meta+idx blocks");
    rbIdx.close();
    const idxBytes = F.readBytes(idxDir.join("idx.mds"));
    a.ok(idxBytes.length >= 32768, `idx.mds grew to ${idxBytes.length} bytes (>= 2 blocks)`);
    const rbIdxOk = rawMmapds.RoaringBitmap.open({ path: idxDir, readOnly: true });
    a.eq(rbIdxOk.size, 2400, "idx.mds multi-block reopen exact");
    a.eq(await rbIdxOk.verify(), true, "idx.mds multi-block verify");
    rbIdxOk.close();
    idxBytes[20000] ^= 0x40;
    F.writeFile(idxDir.join("idx.mds"), idxBytes);
    a.throws(() => rawMmapds.RoaringBitmap.open({ path: idxDir, readOnly: true }), /corrupt/i,
        "Corrupted second idx.mds block MUST fail closed");
});

await t.run();

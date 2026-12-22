// covers: contract dyna:mmapds.TDigest dyna:mmapds.RoaringBitmap dyna:mmapds.Interner dyna:mmapds.Trie dyna:mmapds.PatriciaTrie dyna:mmapds.XArray dyna:mmapds.InvertedIndex dyna:mmapds.Graph dyna:mmapds.LRU dyna:mmapds.Multiset dyna:mmapds.Multimap dyna:mmapds.BiMap dyna:mmapds.Table dyna:mmapds.ConsistentHash dyna:mmapds.TopK -- Adversarial Red-Team torture suite (part 2)
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_mmapds_torture_2");
import * as fs from "dyna:file";
import * as rawMmapds from "dyna:mmapds";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";
const { mmapds, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "torture2");
const {
    TDigest, RoaringBitmap, Interner, Trie, PatriciaTrie, XArray,
    InvertedIndex, Graph, LRU, Multiset, Multimap, BiMap, Table,
    ConsistentHash, TopK,
} = mmapds;

let passed = 0, failed = 0;
const failures = [];
function ok(cond, msg) {
    if (cond) passed++;
    else {
        failed++;
        failures.push(msg);
        print("  FAIL: " + msg);
    }
}
function throws(fn, msg) {
    let threw = false;
    try { fn(); } catch (e) { threw = true; }
    ok(threw, msg + (threw ? "" : " (did NOT throw)"));
}
async function rejects(fn, msg) {
    let threw = false;
    try { await fn(); } catch (e) { threw = true; }
    ok(threw, msg + (threw ? "" : " (did NOT reject)"));
}
function sleep(ms) {
    return new Promise((r) => setTimeout(r, ms));
}

const baseDir = mdsTmpPath("mds_torture2");
await fs.makeDir(new fs.Path(baseDir), { recursive: true });
function mkPath(name) { return new fs.Path(`${baseDir}/${name}`); }

// ============================================================================
// 1. Constructor & Options Fuzzing across all 15 classes
// ============================================================================
await __kitS.section("ctor_and_options_fuzz", async () => {
    const ctors = [
        ["TDigest", () => TDigest()],
        ["RoaringBitmap", () => RoaringBitmap()],
        ["Interner", () => Interner()],
        ["Trie", () => Trie()],
        ["PatriciaTrie", () => PatriciaTrie()],
        ["XArray", () => XArray()],
        ["InvertedIndex", () => InvertedIndex()],
        ["Graph", () => Graph()],
        ["LRU", () => LRU({ capacity: 10 })],
        ["Multiset", () => Multiset()],
        ["Multimap", () => Multimap()],
        ["BiMap", () => BiMap()],
        ["Table", () => Table()],
        ["ConsistentHash", () => ConsistentHash()],
        ["TopK", () => TopK({ k: 5 })],
    ];
    for (const [name, fn] of ctors) {
        throws(fn, `${name} without new must throw`);
    }

    // Invalid partitionSize, metaPartitionSize, maxResidentBytes, readOnly without path, non-object opts, hostile opts
    const badOpts = [
        42, "str", true, [],
        { partitionSize: 0 },
        { partitionSize: -65536 },
        { partitionSize: 32768 },
        { partitionSize: 65535 },
        { partitionSize: 65537 },
        { partitionSize: 98304 },
        { partitionSize: 134217728 },
        { partitionSize: NaN },
        { partitionSize: Infinity },
        { partitionSize: 65536.5 },
        { metaPartitionSize: 0 },
        { metaPartitionSize: 8192 },
        { metaPartitionSize: 33554432 },
        { maxResidentBytes: 0 },
        { maxResidentBytes: 16384 },
        { maxResidentBytes: -1 },
        { maxResidentBytes: NaN },
        { maxResidentBytes: Infinity },
        { readOnly: true },
        { readOnly: "yes" },
        { preload: 1 },
        { path: "" },
        { path: 123 },
        { get partitionSize() { throw new Error("hostile partitionSize"); } },
        { get path() { throw new Error("hostile path"); } },
        { get readOnly() { throw new Error("hostile readOnly"); } },
    ];
    for (let i = 0; i < badOpts.length; i++) {
        const o = badOpts[i];
        throws(() => new RoaringBitmap(o), `RoaringBitmap badOpts[${i}]`);
        throws(() => new Interner(o), `Interner badOpts[${i}]`);
        throws(() => new Trie(o), `Trie badOpts[${i}]`);
        throws(() => new XArray(o), `XArray badOpts[${i}]`);
        throws(() => new Multiset(o), `Multiset badOpts[${i}]`);
        throws(() => new Multimap(o), `Multimap badOpts[${i}]`);
        throws(() => new BiMap(o), `BiMap badOpts[${i}]`);
        throws(() => new Table(o), `Table badOpts[${i}]`);
        if (typeof o === "object" && o !== null && !Array.isArray(o)) {
            throws(() => new TopK(Object.assign(Object.create(Object.getPrototypeOf(o)), Object.getOwnPropertyDescriptors(o) ? (() => { const d = Object.getOwnPropertyDescriptors(o); d.k = { value: 5, enumerable: true }; return Object.defineProperties({}, d); })() : { k: 5 })), `TopK badOpts[${i}]`);
        } else {
            throws(() => new TopK(o), `TopK badOpts[${i}]`);
        }
    }

    // Null/undefined options should succeed on zero-arg-option classes
    const optClasses = [
        ["RoaringBitmap", (o) => new RoaringBitmap(o)],
        ["Interner", (o) => new Interner(o)],
        ["Trie", (o) => new Trie(o)],
        ["PatriciaTrie", (o) => new PatriciaTrie(o)],
        ["XArray", (o) => new XArray(o)],
        ["InvertedIndex", (o) => new InvertedIndex(o)],
        ["Graph", (o) => new Graph(o)],
        ["Multiset", (o) => new Multiset(o)],
        ["Multimap", (o) => new Multimap(o)],
        ["BiMap", (o) => new BiMap(o)],
        ["Table", (o) => new Table(o)],
        ["ConsistentHash", (o) => new ConsistentHash(o)],
    ];
    for (const [name, make] of optClasses) {
        for (const v of [undefined, null]) {
            let inst = null;
            try {
                inst = make(v);
                ok(inst && inst.closed === false, `${name}(${String(v)}) succeeds`);
            } catch (e) {
                ok(false, `${name}(${String(v)}) unexpectedly threw: ${e}`);
            } finally {
                if (inst && !inst.closed) inst.close();
            }
        }
    }

    // Open nonexistent path & wrong class kind
    throws(() => RoaringBitmap.open({ path: mkPath("does_not_exist") }), "open nonexistent throws");
    if (isDisk) {
        const pTd = mkPath("kind_td");
        const td = new TDigest({ path: pTd });
        td.add(1.0);
        await td.persist();
        td.close();
        throws(() => RoaringBitmap.open({ path: pTd }), "RoaringBitmap.open on TDigest path throws");
        throws(() => TopK.open({ path: pTd }), "TopK.open on TDigest path throws");
        throws(() => Graph.open({ path: pTd }), "Graph.open on TDigest path throws");
    }
});

// ============================================================================
// 2. TDigest
// ============================================================================
await __kitS.section("tdigest_torture", async () => {
    for (const bad of [0, -1, 9, 9.9, 10001, NaN, Infinity, -Infinity, null, "100", false]) {
        throws(() => new TDigest({ compression: bad }), `TDigest bad compression ${String(bad)}`);
    }
    throws(() => new TDigest(10), "TDigest positional compression rejected");
    const tdMin = new TDigest({ compression: 10 });
    ok(tdMin.compression === 10, "TDigest compression=10");
    tdMin.close();
    const tdMax = new TDigest({ compression: 10000 });
    ok(tdMax.compression === 10000, "TDigest compression=10000");
    tdMax.close();

    // Empty behavior
    const td = new TDigest({ partitionSize: 65536 });
    ok(td.count === 0 && td.min === undefined && td.max === undefined && td.mean === undefined && td.centroids === 0,
        "TDigest empty getters");
    ok(Number.isNaN(td.quantile(0.5)), "TDigest empty quantile is NaN");
    ok(Number.isNaN(td.cdf(0)), "TDigest empty cdf is NaN");
    ok((await td.quantiles([])).length === 0, "TDigest empty quantiles([])");
    ok((await td.cdfs([])).length === 0, "TDigest empty cdfs([])");
    throws(() => td.quantile(NaN), "TDigest quantile(NaN) throws");
    throws(() => td.cdf(NaN), "TDigest cdf(NaN) throws");
    await rejects(() => td.quantiles([0.5, NaN]), "TDigest quantiles([NaN]) rejects");
    await rejects(() => td.cdfs([0, NaN]), "TDigest cdfs([NaN]) rejects");

    // NaN/Infinity/bad weight rejection
    throws(() => td.add(), "TDigest.add() missing arg");
    throws(() => td.add(NaN), "TDigest.add(NaN)");
    throws(() => td.add(Infinity), "TDigest.add(Infinity)");
    throws(() => td.add(-Infinity), "TDigest.add(-Infinity)");
    throws(() => td.add(1, 0), "TDigest.add weight=0");
    throws(() => td.add(1, -0), "TDigest.add weight=-0");
    throws(() => td.add(1, -5), "TDigest.add weight=-5");
    throws(() => td.add(1, NaN), "TDigest.add weight=NaN");
    throws(() => td.add(1, Infinity), "TDigest.add weight=Infinity");
    await rejects(() => td.addMany([1, NaN]), "TDigest.addMany with NaN rejects");
    await rejects(() => td.addMany([1, 2], [1]), "TDigest.addMany mismatched lengths rejects");
    await rejects(() => td.addMany([1, 2], [1, 0]), "TDigest.addMany zero weight rejects");

    // Identical values
    for (let i = 0; i < 500; i++) td.add(42.5);
    ok(td.count === 500 && td.min === 42.5 && td.max === 42.5 && td.mean === 42.5, "TDigest identical stats");
    ok(td.quantile(0) === 42.5 && td.quantile(0.5) === 42.5 && td.quantile(1) === 42.5, "TDigest identical quantiles");
    ok(td.quantile(-0.1) === 42.5 && td.quantile(1.1) === 42.5, "TDigest out-of-range q clamps");
    ok(td.cdf(42.4) === 0 && td.cdf(42.5) === 1 && td.cdf(42.6) === 1, "TDigest identical cdf");
    ok(td.cdf(-Infinity) === 0 && td.cdf(Infinity) === 1, "TDigest cdf at +/-Infinity");
    td.clear();
    ok(td.count === 0 && td.min === undefined, "TDigest clear resets");

    // Extreme weights and values
    td.add(10, 1e-12);
    td.add(20, 1e12);
    ok(td.min === 10 && td.max === 20, "TDigest extreme weights min/max");
    ok(td.quantile(0.5) >= 10 && td.quantile(0.5) <= 20, "TDigest extreme weights median in range");
    td.clear();

    td.add(-1e300, 1);
    td.add(1e300, 1);
    ok(td.min === -1e300 && td.max === 1e300 && td.mean === 0, "TDigest +/-1e300 mean=0");
    ok(Number.isFinite(td.quantile(0.5)), "TDigest +/-1e300 quantile(0.5) finite: " + td.quantile(0.5));
    ok(Number.isFinite(td.cdf(0)), "TDigest +/-1e300 cdf(0) finite: " + td.cdf(0));
    throws(() => td.add(1e300, 1e12), "TDigest x*w overflow throws");
    td.clear();

    // -0 value
    td.add(-0, 1);
    ok(td.count === 1 && td.min === 0 && td.max === 0, "TDigest -0 value");
    td.clear();

    // Merge with self, empty, and different partitionSize/compression
    const tdA = new TDigest({ compression: 20, partitionSize: 65536 });
    const tdB = new TDigest({ compression: 200, partitionSize: 131072 });
    const tdEmpty = new TDigest({ compression: 50 });
    for (let i = 1; i <= 1000; i++) tdA.add(i);
    for (let i = 1001; i <= 2000; i++) tdB.add(i);
    tdA.merge(tdEmpty);
    ok(tdA.count === 1000, "TDigest merge(empty) no-op");
    tdEmpty.merge(tdA);
    ok(tdEmpty.count === 1000 && tdEmpty.min === 1 && tdEmpty.max === 1000, "TDigest empty.merge(nonEmpty)");
    const preCount = tdA.count;
    tdA.merge(tdA);
    ok(tdA.count === preCount * 2, "TDigest self-merge doubles count");
    tdA.merge(tdB);
    ok(tdA.count === 3000 && tdA.min === 1 && tdA.max === 2000, "TDigest merge different partitionSize/compression");
    throws(() => tdA.merge({}), "TDigest merge non-TDigest throws");
    tdA.close(); tdB.close(); tdEmpty.close();

    // Persist + readOnly reopen + use-after-close
    const p = mkPath("td_ro");
    const tdDisk = new TDigest({ compression: 50, path: p, partitionSize: 65536 });
    await tdDisk.addMany(Float64Array.from({ length: 2000 }, (_, i) => i));
    await tdDisk.persist();
    ok(await tdDisk.verify(), "TDigest verify on disk");
    tdDisk.close();

    let tdClosed = tdDisk;
    if (isDisk) {
        const tdRo = TDigest.open({ path: p, readOnly: true });
        ok(tdRo.count === 2000 && tdRo.min === 0 && tdRo.max === 1999, "TDigest readOnly stats");
        const qs = await tdRo.quantiles([0, 0.25, 0.5, 0.75, 1]);
        ok(qs[0] === 0 && qs[4] === 1999 && Math.abs(qs[2] - 1000) < 30, "TDigest readOnly quantiles ok");
        const cs = await tdRo.cdfs([-10, 0, 1000, 2000]);
        ok(cs[0] === 0 && cs[3] === 1 && cs[2] > 0.4 && cs[2] < 0.6, "TDigest readOnly cdfs ok");
        throws(() => tdRo.add(1), "TDigest readOnly add throws");
        await rejects(() => tdRo.addMany([1]), "TDigest readOnly addMany rejects");
        throws(() => tdRo.merge(td), "TDigest readOnly merge throws");
        throws(() => tdRo.clear(), "TDigest readOnly clear throws");
        await rejects(() => tdRo.persist(), "TDigest readOnly persist rejects");
        ok(await tdRo.verify(), "TDigest readOnly verify stays clean");
        tdRo.close();
        tdClosed = tdRo;
    }
    ok(tdClosed.closed === true, "TDigest closed flag");
    tdClosed.close(); // double close idempotent
    throws(() => tdClosed.add(1), "TDigest closed add throws");
    throws(() => tdClosed.quantile(0.5), "TDigest closed quantile throws");
    throws(() => tdClosed.count, "TDigest closed getter throws");
    await rejects(() => tdClosed.quantiles([0.5]), "TDigest closed quantiles rejects");
    td.close();
});

// ============================================================================
// 3. RoaringBitmap
// ============================================================================
await __kitS.section("roaring_bitmap_torture", async () => {
    const rb = new RoaringBitmap({ partitionSize: 65536 });
    ok(rb.isEmpty() && rb.size === 0 && rb.min() === undefined && rb.max() === undefined, "RB empty");
    ok(rb.rank(0) === 0 && rb.select(0) === undefined, "RB empty rank/select");

    // Validation
    for (const bad of [-1, 4294967296, 1.5, NaN, Infinity, -Infinity, "0", 0n, null]) {
        throws(() => rb.add(bad), `RB.add(${String(bad)}) throws`);
        throws(() => rb.has(bad), `RB.has(${String(bad)}) throws`);
    }
    throws(() => rb.select(-1), "RB.select(-1) throws");
    throws(() => rb.select(4294967297), "RB.select(>2^32) throws");

    // Boundaries 0, -0, 65535, 65536, 0xFFFFFFFF
    ok(rb.tryAdd(-0) === true, "RB tryAdd(-0)");
    ok(rb.tryAdd(0) === false, "RB tryAdd(0) dup false");
    ok(rb.has(0) && rb.has(-0), "RB has 0 and -0");
    rb.add(65535).add(65536).add(0xFFFFFFFF);
    ok(rb.size === 4 && rb.min() === 0 && rb.max() === 0xFFFFFFFF, "RB boundary min/max/size");
    ok(rb.rank(0) === 1 && rb.rank(65535) === 2 && rb.rank(65536) === 3 && rb.rank(0xFFFFFFFF) === 4, "RB boundary ranks");
    ok(rb.select(0) === 0 && rb.select(3) === 0xFFFFFFFF && rb.select(4) === undefined, "RB boundary selects");
    rb.clear();

    // Array -> Bitmap -> Array -> Empty transitions + addRange/removeRange holes
    rb.addRange(0, 100000);
    ok(rb.size === 100000 && rb.min() === 0 && rb.max() === 99999, "RB addRange(0, 100000)");
    rb.removeRange(100, 50000); // hole across container 0
    rb.removeRange(65000, 70000); // hole across container boundary 0..1
    ok(rb.size === 100000 - 49900 - 5000, "RB removeRange holes size: " + rb.size);
    ok(rb.has(99) && !rb.has(100) && !rb.has(49999) && rb.has(50000), "RB hole 1 edges");
    ok(rb.has(64999) && !rb.has(65000) && !rb.has(69999) && rb.has(70000), "RB hole 2 edges");
    // Empty/inverted range no-ops
    rb.addRange(500, 500);
    rb.addRange(500, 100);
    rb.removeRange(500, 100);
    ok(rb.rangeCardinality(500, 100) === 0 && rb.rangeCardinality(0, 100) === 100, "RB rangeCardinality");
    // Upper bound 2^32 covering 0xFFFFFFFF
    rb.addRange(0xFFFFFFF0, 0x100000000);
    ok(rb.has(0xFFFFFFFF) && rb.rangeCardinality(0xFFFFFFF0, 0x100000000) === 16, "RB range up to 2^32");
    // Shrink container back to array then empty
    rb.removeRange(0, 100000);
    ok(rb.size === 16 && rb.min() === 0xFFFFFFF0, "RB shrunk to 16 elems");
    rb.removeRange(0xFFFFFFF0, 0x100000000);
    ok(rb.isEmpty() && rb.size === 0, "RB completely emptied via removeRange");

    // Set algebra: self, disjoint, different partitionSize
    const a = new RoaringBitmap({ partitionSize: 65536 });
    const b = new RoaringBitmap({ partitionSize: 131072 });
    const empty1 = new RoaringBitmap();
    const empty2 = new RoaringBitmap();
    ok(empty1.jaccard(empty2) === 1.0, "RB empty jaccard === 1");
    ok(empty1.isSubsetOf(empty2) && !empty1.intersects(empty2), "RB empty subset/intersects");

    a.addRange(0, 5000).addRange(131072, 131080); // bitmap + array containers
    b.addRange(2500, 7500).addRange(262144, 262150);
    ok(a.andCardinality(b) === 2500, "RB andCard");
    ok(a.orCardinality(b) === 7514, "RB orCard");
    ok(a.xorCardinality(b) === 5014, "RB xorCard");
    ok(a.andNotCardinality(b) === 2508, "RB andNotCard");
    ok(a.intersects(b) && !a.isSubsetOf(b), "RB intersects/subset");

    // Self operations
    a.and(a);
    ok(a.size === 5008, "RB a.and(a) unchanged");
    a.or(a);
    ok(a.size === 5008, "RB a.or(a) unchanged");
    const aClone = new RoaringBitmap();
    aClone.or(a);
    aClone.xor(aClone);
    ok(aClone.isEmpty(), "RB a.xor(a) empties");
    aClone.or(a);
    aClone.andNot(aClone);
    ok(aClone.isEmpty(), "RB a.andNot(a) empties");
    aClone.close();

    // Cross partitionSize mutating binops
    a.and(b);
    ok(a.size === 2500 && a.min() === 2500 && a.max() === 4999, "RB a.and(b) cross-partSize");
    a.or(b);
    ok(a.size === 5006, "RB a.or(b)");
    a.xor(b);
    ok(a.isEmpty(), "RB a.xor(b) after a==b");
    a.addRange(0, 100);
    a.andNot(b);
    ok(a.size === 100, "RB disjoint andNot");
    a.close(); b.close(); empty1.close(); empty2.close();

    // Async addMany/removeMany/hasMany/toArray/scan pagination
    await rb.addMany([]);
    ok((await rb.toArray()).length === 0, "RB empty toArray");
    await rejects(() => rb.addMany(new Int32Array([1, -1])), "RB addMany negative Int32Array rejects");
    await rb.addMany(new Uint32Array([0, 10, 65536, 65537, 0xFFFFFFFF]));
    const hm = await rb.hasMany([0, 5, 65536, 0xFFFFFFFF]);
    ok(hm[0] === 1 && hm[1] === 0 && hm[2] === 1 && hm[3] === 1, "RB hasMany");
    await rejects(() => rb.scan(0, 100, { limit: 0 }), "RB scan limit=0 rejects");
    let cursor = undefined;
    const scanned = [];
    while (true) {
        const pg = await rb.scan(0, 0xFFFFFFFF, cursor === undefined ? { limit: 1 } : { after: cursor, limit: 1 });
        scanned.push(...pg.items);
        if (pg.done) break;
        cursor = pg.nextCursor;
        if (scanned.length > 20) break;
    }
    ok(scanned.length === 5 && scanned[0] === 0 && scanned[4] === 0xFFFFFFFF, "RB scan limit=1 pagination: " + scanned.join(","));
    const afterMax = await rb.scan(0, 0xFFFFFFFF, { after: 0xFFFFFFFF, limit: 10 });
    ok(afterMax.items.length === 0 && afterMax.done === true, "RB scan after=UINT32_MAX");

    // Persist + readOnly + compact + close
    const p = mkPath("rb_ro");
    const rbd = new RoaringBitmap({ path: p, partitionSize: 65536 });
    rbd.addRange(0, 5000).add(0xFFFFFFFF);
    await rbd.compact();
    await rbd.persist();
    ok(await rbd.verify(), "RB verify");
    rbd.close();

    let rbClosed = rbd;
    if (isDisk) {
        const rbro = RoaringBitmap.open({ path: p, readOnly: true });
        ok(rbro.size === 5001 && rbro.has(0xFFFFFFFF), "RB readOnly reads");
        throws(() => rbro.add(99999), "RB readOnly add");
        throws(() => rbro.tryAdd(99999), "RB readOnly tryAdd");
        throws(() => rbro.delete(0), "RB readOnly delete");
        throws(() => rbro.addRange(10, 20), "RB readOnly addRange");
        throws(() => rbro.removeRange(10, 20), "RB readOnly removeRange");
        throws(() => rbro.clear(), "RB readOnly clear");
        throws(() => rbro.or(rb), "RB readOnly or");
        await rejects(() => rbro.addMany([99999]), "RB readOnly addMany");
        await rejects(() => rbro.removeMany([0]), "RB readOnly removeMany");
        await rejects(() => rbro.compact(), "RB readOnly compact");
        rbro.close();
        rbClosed = rbro;
    }
    throws(() => rbClosed.has(0), "RB closed has throws");
    rb.close();
});

// ============================================================================
// 4. Interner
// ============================================================================
await __kitS.section("interner_torture", async () => {
    const it = new Interner({ partitionSize: 65536 });
    // Empty string as first entry
    const idEmpty = it.intern("");
    ok(idEmpty === 0 && it.size === 1 && it.has("") && it.lookup("") === 0 && it.get(0) === "", "Interner empty string");
    // NUL bytes
    const idN1 = it.intern("a\0b");
    const idN2 = it.intern("a\0c");
    const idN3 = it.intern("a");
    ok(idN1 !== idN2 && idN2 !== idN3 && idN1 !== idN3, "Interner NUL distinct IDs");
    ok(it.get(idN1) === "a\0b" && it.get(idN2) === "a\0c" && it.get(idN3) === "a", "Interner NUL roundtrip");
    // UTF-8
    const uStr = "🚀🔥\0日本語";
    const idU = it.intern(uStr);
    ok(it.get(idU) === uStr && it.lookup(uStr) === idU, "Interner UTF-8 + NUL");

    // 100KB string: fails cleanly on 64KB default partitionSize, succeeds on 256KB partitionSize
    const big100k = "K".repeat(100 * 1024);
    throws(() => it.intern(big100k), "Interner 100KB on 64KB partSize throws RangeError");
    const itDef = new Interner();
    throws(() => itDef.intern(big100k), "Interner 100KB on 64KB default partSize throws RangeError (un-chunked)");
    itDef.close();
    const itBig = new Interner({ partitionSize: 262144 });
    const idBig = itBig.intern(big100k);
    ok(itBig.get(idBig) === big100k && itBig.lookup(big100k) === idBig, "Interner 100KB on 256KB partSize ok");
    itBig.close();

    // Duplicate internMany + lookupMany + getMany
    const im = await it.internMany(["dup", "dup", "unique1", "dup", ""]);
    ok(im[0] === im[1] && im[1] === im[3] && im[4] === 0 && im[0] !== im[2], "Interner duplicate internMany");
    const lm = await it.lookupMany(["dup", "missing_xyz", "", "a\0b", "also_missing"]);
    ok(lm[0] === im[0] && lm[1] === -1 && lm[2] === 0 && lm[3] === idN1 && lm[4] === -1, "Interner lookupMany mix");
    ok((await it.internMany([])).length === 0, "Interner internMany([])");
    ok((await it.lookupMany([])).length === 0, "Interner lookupMany([])");
    ok((await it.getMany([])).length === 0, "Interner getMany([])");

    // Invalid get IDs
    for (const bad of [-1, 999999, 0xFFFFFFFF, NaN, Infinity, 1.5, "0", null, undefined]) {
        ok(it.get(bad) === undefined, `Interner.get(${String(bad)}) === undefined`);
    }
    const gm = await it.getMany([0, idN1, 999999]);
    ok(gm[0] === "" && gm[1] === "a\0b" && gm[2] === undefined, "Interner getMany mix");
    await rejects(() => it.getMany(new Int32Array([0, -1])), "Interner getMany negative Int32Array rejects");

    // Rehash + multi-partition ID table churn
    for (let i = 0; i < 2500; i++) it.intern("str_" + i + "_" + "x".repeat(20));
    ok(it.size >= 2506, "Interner 2500+ rehash churn");
    ok(it.get(it.lookup("str_2499_" + "x".repeat(20))) === "str_2499_" + "x".repeat(20), "Interner lookup after rehash");

    // Clear + reuse
    it.clear();
    ok(it.size === 0 && !it.has("") && it.intern("fresh") === 0, "Interner clear resets IDs to 0");

    // Persist + readOnly reopen
    const p = mkPath("int_ro");
    const itd = new Interner({ path: p, partitionSize: 65536 });
    itd.intern("");
    itd.intern("hello\0world");
    await itd.persist();
    ok(await itd.verify(), "Interner verify");
    itd.close();

    let itClosed = itd;
    if (isDisk) {
        const itro = Interner.open({ path: p, readOnly: true });
        ok(itro.size === 2 && itro.get(0) === "" && itro.get(1) === "hello\0world", "Interner readOnly reads");
        throws(() => itro.intern("new"), "Interner readOnly intern");
        await rejects(() => itro.internMany(["new"]), "Interner readOnly internMany");
        throws(() => itro.clear(), "Interner readOnly clear");
        itro.close();
        itClosed = itro;
    }
    throws(() => itClosed.lookup(""), "Interner closed lookup throws");
    it.close();
});

// ============================================================================
// 5. Trie
// ============================================================================
await __kitS.section("trie_torture", async () => {
    const tr = new Trie({ partitionSize: 65536 });
    ok(tr.size === 0 && !tr.has("") && !tr.hasPrefix("") && tr.longestPrefix("abc") === "", "Trie empty");

    // Empty string & NUL bytes
    tr.insert("").insert("a\0b").insert("a\0c").insert("a");
    ok(tr.size === 4 && tr.has("") && tr.has("a\0b") && tr.has("a\0c") && tr.has("a"), "Trie empty + NUL");
    ok(tr.longestPrefix("xyz") === "", "Trie longestPrefix matches empty key");
    ok(tr.longestPrefix("a\0bd") === "a\0b", "Trie longestPrefix NUL");
    ok(tr.delete("") === true && tr.delete("") === false && tr.size === 3, "Trie delete empty");

    // 15KB deep key
    const deep = "d".repeat(15360);
    tr.insert(deep);
    ok(tr.has(deep) && tr.hasPrefix("d".repeat(10000)) && tr.longestPrefix(deep + "extra") === deep, "Trie 15KB deep key");
    const deepKeys = await tr.keysWithPrefix("d".repeat(15000));
    ok(deepKeys.length === 1 && deepKeys[0] === deep, "Trie keysWithPrefix 15KB");
    ok(tr.delete(deep) === true && !tr.has(deep) && !tr.hasPrefix("d"), "Trie delete 15KB prunes branch");

    // Deleting prefixes vs leaves
    tr.clear();
    tr.insert("a").insert("ab").insert("abc");
    ok(tr.delete("ab") === true && tr.has("a") && !tr.has("ab") && tr.has("abc") && tr.size === 2, "Trie delete middle prefix");
    ok(tr.delete("abc") === true && tr.has("a") && !tr.hasPrefix("ab") && tr.size === 1, "Trie delete leaf prunes");
    ok(tr.delete("a") === true && tr.size === 0 && !tr.hasPrefix(""), "Trie delete last key");
    ok((await tr.keysWithPrefix("")).length === 0, "Trie empty keysWithPrefix('')");
    ok((await tr.keysWithPrefix("nonexistent")).length === 0, "Trie nonexistent keysWithPrefix");
    ok((await tr.keysWithPrefix()).length === 0, "Trie undefined keysWithPrefix");

    // Persist + readOnly
    const p = mkPath("trie_ro");
    const td = new Trie({ path: p, partitionSize: 65536 });
    td.insert("alpha").insert("alphabet").insert("beta");
    await td.persist();
    ok(await td.verify(), "Trie verify");
    td.close();

    let trClosed = td;
    if (isDisk) {
        const tro = Trie.open({ path: p, readOnly: true });
        ok(tro.size === 3 && tro.longestPrefix("alphabetical") === "alphabet", "Trie readOnly reads");
        ok((await tro.keysWithPrefix("alp")).length === 2, "Trie readOnly keysWithPrefix");
        throws(() => tro.insert("gamma"), "Trie readOnly insert");
        throws(() => tro.delete("alpha"), "Trie readOnly delete");
        throws(() => tro.clear(), "Trie readOnly clear");
        tro.close();
        trClosed = tro;
    }
    throws(() => trClosed.has("alpha"), "Trie closed has");
    tr.close();
});

// ============================================================================
// 6. PatriciaTrie
// ============================================================================
await __kitS.section("patricia_trie_torture", async () => {
    throws(() => new PatriciaTrie({ keys: "invalid" }), "PatriciaTrie invalid keys mode");
    throws(() => new PatriciaTrie({ keys: 123 }), "PatriciaTrie numeric keys mode");

    // String mode
    const pt = new PatriciaTrie({ partitionSize: 65536 });
    ok(pt.size === 0 && pt.longestPrefix("foo") === undefined, "PT empty");
    throws(() => pt.set(new Uint8Array([1, 2]), "v"), "PT string mode rejects Uint8Array");
    pt.set("", "rootVal").set("a\0b", { n: 1 }).set("a", "short").set("ab", "mid").set("abc", "leaf");
    ok(pt.get("") === "rootVal" && pt.get("a\0b").n === 1, "PT empty & NUL keys");
    const lp0 = pt.longestPrefix("zzz");
    ok(lp0 && lp0[0] === "" && lp0[1] === "rootVal", "PT longestPrefix empty root match");
    const lp1 = pt.longestPrefix("abcd");
    ok(lp1 && lp1[0] === "abc" && lp1[1] === "leaf", "PT longestPrefix partial");
    ok(pt.delete("ab") === true && pt.has("a") && pt.has("abc") && !pt.has("ab"), "PT delete middle");
    // 15KB deep key
    const deep = "p".repeat(15360);
    pt.set(deep, "deepVal");
    ok(pt.get(deep) === "deepVal" && pt.longestPrefix(deep + "!")[1] === "deepVal", "PT 15KB deep");
    ok(pt.delete(deep) === true && pt.get(deep) === undefined, "PT delete 15KB");
    // Overwrite value with blob
    pt.set("a", "x".repeat(5000));
    pt.set("a", "y".repeat(5000));
    ok(pt.get("a") === "y".repeat(5000), "PT overwrite blob");
    ok((await pt.withPrefix("nonexistent")).length === 0, "PT withPrefix nonexistent");
    ok((await pt.withPrefix("")).length === 4, "PT withPrefix empty");
    pt.close();

    // Bytes mode
    const pb = new PatriciaTrie({ keys: "bytes", partitionSize: 65536 });
    throws(() => pb.set("str", 1), "PT bytes mode rejects string");
    const kEmpty = new Uint8Array(0);
    const kBin1 = new Uint8Array([0x00, 0xFF, 0x00]);
    const kBin2 = new Uint8Array([0x00, 0xFF, 0x01]);
    const backing = new Uint8Array([9, 9, 0x00, 0xFF, 0x00, 9]);
    const kSub = backing.subarray(2, 5);
    pb.set(kEmpty, "e").set(kBin1, "b1").set(kBin2, "b2");
    ok(pb.get(kSub) === "b1" && pb.get(kBin2) === "b2" && pb.get(kEmpty) === "e", "PT bytes subarray & 0x00/0xFF");
    const bDeep = new Uint8Array(15360).fill(0xFE);
    pb.set(bDeep, 99);
    ok(pb.get(bDeep) === 99 && pb.delete(bDeep) === true, "PT bytes 15KB");
    const wp = await pb.withPrefix(new Uint8Array([0x00, 0xFF]));
    ok(wp.length === 2 && wp[0][0] instanceof Uint8Array, "PT bytes withPrefix returns Uint8Array");
    pb.close();

    // CIDR mode (IPv4 + IPv6 + malformed + mixing)
    const pc = new PatriciaTrie({ partitionSize: 65536 });
    pc.addCIDR("0.0.0.0/0", "default4");
    pc.addCIDR("10.0.0.0/8", "ten");
    pc.addCIDR("10.1.2.3/32", "host");
    pc.addCIDR("192.168.1.5", "bare4");
    pc.addCIDR("::/0", "default6");
    pc.addCIDR("2001:db8::/32", "doc6");
    pc.addCIDR("2001:db8::1/128", "host6");
    ok(pc.matchIP("10.1.2.3") === "host", "PT CIDR /32 match");
    ok(pc.matchIP("10.9.9.9") === "ten", "PT CIDR /8 match");
    ok(pc.matchIP("8.8.8.8") === "default4", "PT CIDR /0 match");
    ok(pc.matchIP("192.168.1.5") === "bare4", "PT CIDR bare IPv4");
    ok(pc.matchIP("2001:db8::1") === "host6", "PT CIDR /128 match");
    ok(pc.matchIP("2001:db8::abcd") === "doc6", "PT CIDR /32 v6 match");
    ok(pc.matchIP("2606:4700::1") === "default6", "PT CIDR ::/0 match");
    // Host bits set in prefix (e.g. 172.16.5.9/16 -> should mask to 172.16.0.0/16)
    pc.addCIDR("172.16.5.9/16", "rfc1918");
    ok(pc.matchIP("172.16.99.1") === "rfc1918", "PT CIDR masks host bits: got " + pc.matchIP("172.16.99.1"));

    for (const bad of ["", "999.0.0.1/8", "10.0.0.0/33", "10.0.0.0/-1", "::/129", "not-an-ip", "10.0.0.0/abc", 123]) {
        throws(() => pc.addCIDR(bad, "x"), `PT addCIDR(${String(bad)}) throws`);
    }
    for (const bad of ["", "999.0.0.1", "10.0.0.0/8", "not-an-ip", "::ggg", 123]) {
        throws(() => pc.matchIP(bad), `PT matchIP(${String(bad)}) throws`);
    }
    ok(pc.deleteCIDR("10.1.2.3/32") === true && pc.matchIP("10.1.2.3") === "ten", "PT deleteCIDR fallback");
    ok(pc.deleteCIDR("10.1.2.3/32") === false, "PT deleteCIDR missing");

    // Mixing string & CIDR in same PatriciaTrie
    const sizeBefore = pc.size;
    pc.set("hello", "world");
    ok(pc.size === sizeBefore + 1 && pc.get("hello") === "world" && pc.matchIP("10.1.2.3") === "ten", "PT mix string + CIDR");
    const strEntries = await pc.withPrefix("");
    ok(strEntries.length === 1 && strEntries[0][0] === "hello", "PT withPrefix only enumerates string tree (not CIDR)");
    pc.close();

    // Persist + readOnly
    const p = mkPath("pt_ro");
    const ptd = new PatriciaTrie({ path: p, partitionSize: 65536 });
    ptd.set("k1", { a: 1 }).addCIDR("10.0.0.0/8", "net10");
    await ptd.persist();
    ok(await ptd.verify(), "PT verify");
    ptd.close();

    let ptClosed = ptd;
    if (isDisk) {
        const ptro = PatriciaTrie.open({ path: p, readOnly: true });
        ok(ptro.get("k1").a === 1 && ptro.matchIP("10.2.3.4") === "net10", "PT readOnly reads");
        throws(() => ptro.set("k2", 2), "PT readOnly set");
        throws(() => ptro.delete("k1"), "PT readOnly delete");
        throws(() => ptro.addCIDR("1.0.0.0/8", "x"), "PT readOnly addCIDR");
        throws(() => ptro.deleteCIDR("10.0.0.0/8"), "PT readOnly deleteCIDR");
        ptro.close();
        ptClosed = ptro;
    }
    throws(() => ptClosed.get("k1"), "PT closed get");
});

// ============================================================================
// 7. XArray
// ============================================================================
await __kitS.section("xarray_torture", async () => {
    const xa = new XArray({ partitionSize: 65536 });
    const U64_MAX = (1n << 64n) - 1n;
    const SAFE_MAX = 9007199254740991;

    // Invalid indices
    for (const bad of [-1, -1n, 9007199254740992, 1n << 64n, -(1n << 64n), 1.5, NaN, Infinity, -Infinity, "0", null]) {
        throws(() => xa.set(bad, 1), `XArray.set(${String(bad)}) throws`);
        throws(() => xa.get(bad), `XArray.get(${String(bad)}) throws`);
    }
    // Invalid marks
    for (const bad of [-1, 3, 1.5, NaN, Infinity, "0", null]) {
        throws(() => xa.mark(0, bad), `XArray.mark(0, ${String(bad)}) throws`);
        throws(() => xa.isMarked(0, bad), `XArray.isMarked(0, ${String(bad)}) throws`);
        throws(() => xa.nextMarked(bad), `XArray.nextMarked(${String(bad)}) throws`);
        await rejects(() => xa.findMarked(bad), `XArray.findMarked(${String(bad)}) rejects`);
    }

    // Valid extreme indices
    xa.set(-0, "zero");
    ok(xa.get(0n) === "zero" && xa.get(0) === "zero" && xa.size === 1, "XArray -0 == 0 == 0n");
    xa.set(SAFE_MAX, "safeMax");
    xa.set(1n << 53n, "two53");
    xa.set(U64_MAX, "u64max");
    ok(xa.size === 4 && xa.get(SAFE_MAX) === "safeMax" && xa.get(1n << 53n) === "two53" && xa.get(U64_MAX) === "u64max",
        "XArray extreme indices");

    // Marks: 0, 1, 2; overwrite preserves marks; missing slot returns false
    ok(xa.mark(999, 0) === false && xa.isMarked(999, 0) === false, "XArray mark missing returns false");
    ok(xa.mark(0, 0, true) === true && xa.mark(0, 2, true) === true, "XArray mark 0 & 2");
    ok(xa.mark(U64_MAX, 1, true) === true, "XArray mark at UINT64_MAX");
    xa.set(0, "zeroUpdated");
    ok(xa.isMarked(0, 0) && !xa.isMarked(0, 1) && xa.isMarked(0, 2), "XArray overwrite preserves marks");
    ok(xa.mark(0, 0, false) === true && !xa.isMarked(0, 0), "XArray unmark");

    // next / nextMarked at UINT64_MAX
    const nx1 = xa.next(U64_MAX, U64_MAX);
    ok(nx1 && nx1[0] === U64_MAX && nx1[1] === "u64max", "XArray next at UINT64_MAX");
    const nxm = xa.nextMarked(1, U64_MAX, U64_MAX);
    ok(nxm && nxm[0] === U64_MAX && nxm[1] === "u64max", "XArray nextMarked at UINT64_MAX");
    ok(xa.next(10, 5) === undefined, "XArray next from > max");
    ok(xa.nextMarked(0, 10, 5) === undefined, "XArray nextMarked from > max");

    // findMarked with index > 2^53-1 MUST reject with RangeError
    await rejects(() => xa.findMarked(1, 0n, U64_MAX), "XArray findMarked > 2^53-1 rejects");
    const fmSafe = await xa.findMarked(2, 0, SAFE_MAX);
    ok(fmSafe.length === 1 && fmSafe[0] === 0, "XArray findMarked within safe range ok");
    const fmZeroLim = await xa.findMarked(2, 0, SAFE_MAX, 0);
    ok(fmZeroLim.length === 0, "XArray findMarked limit=0");

    // Scan across UINT64_MAX
    await rejects(() => xa.scan(0, U64_MAX, { limit: 0 }), "XArray scan limit=0 rejects");
    const sc1 = await xa.scan(0n, U64_MAX, { after: U64_MAX, limit: 10 });
    ok(sc1.items.length === 0 && sc1.done === true, "XArray scan after=UINT64_MAX");
    let cur = undefined;
    const allKeys = [];
    while (true) {
        const pg = await xa.scan(0n, U64_MAX, cur === undefined ? { limit: 1 } : { after: cur, limit: 1 });
        for (const [k] of pg.items) allKeys.push(k);
        if (pg.done) break;
        cur = pg.nextCursor;
        if (allKeys.length > 20) break;
    }
    ok(allKeys.length === 4 && allKeys[0] === 0 && allKeys[1] === SAFE_MAX && allKeys[2] === (1n << 53n) && allKeys[3] === U64_MAX,
        "XArray full scan pagination through UINT64_MAX");

    // Multi-partition eraseRange
    xa.clear();
    for (let i = 0; i < 2000; i++) xa.set(i, "payload-" + i + "-" + "x".repeat(40));
    ok(xa.size === 2000, "XArray 2000 entries across partitions");
    const erased = xa.eraseRange(250, 1749);
    ok(erased === 1500 && xa.size === 500 && xa.has(249) && !xa.has(250) && !xa.has(1749) && xa.has(1750),
        "XArray multi-partition eraseRange: erased=" + erased + " size=" + xa.size);
    ok(xa.eraseRange(100, 50) === 0, "XArray eraseRange inverted returns 0");

    // Persist + compact + readOnly
    const p = mkPath("xa_ro");
    const xad = new XArray({ path: p, partitionSize: 65536 });
    xad.set(1, "one").set(U64_MAX, "max");
    xad.mark(1, 0, true);
    await xad.compact();
    await xad.persist();
    ok(await xad.verify(), "XArray verify");
    xad.close();

    let xaClosed = xad;
    if (isDisk) {
        const xaro = XArray.open({ path: p, readOnly: true });
        ok(xaro.size === 2 && xaro.get(U64_MAX) === "max" && xaro.isMarked(1, 0), "XArray readOnly reads");
        throws(() => xaro.set(2, "two"), "XArray readOnly set");
        throws(() => xaro.delete(1), "XArray readOnly delete");
        throws(() => xaro.mark(1, 0, false), "XArray readOnly mark");
        throws(() => xaro.eraseRange(0, 10), "XArray readOnly eraseRange");
        throws(() => xaro.clear(), "XArray readOnly clear");
        xaro.close();
        xaClosed = xaro;
    }
    throws(() => xaClosed.get(1), "XArray closed get");
    xa.close();
});

// ============================================================================
// 8. InvertedIndex
// ============================================================================
await __kitS.section("inverted_index_torture", async () => {
    // Static tokenize
    ok(InvertedIndex.tokenize("").length === 0, "InvIdx tokenize empty");
    ok(InvertedIndex.tokenize("!!!...---   \t\n").length === 0, "InvIdx tokenize punct-only");
    throws(() => InvertedIndex.tokenize(123), "InvIdx tokenize non-string");
    const longTok = "a".repeat(300);
    const tLong = InvertedIndex.tokenize(longTok);
    ok(tLong.length >= 1, "InvIdx tokenize 300-char token: len=" + tLong.length);

    // Bad options
    throws(() => new InvertedIndex({ k1: -0.1 }), "InvIdx k1 < 0");
    throws(() => new InvertedIndex({ k1: NaN }), "InvIdx k1 NaN");
    throws(() => new InvertedIndex({ k1: Infinity }), "InvIdx k1 Infinity");
    throws(() => new InvertedIndex({ b: -0.1 }), "InvIdx b < 0");
    throws(() => new InvertedIndex({ b: 1.1 }), "InvIdx b > 1");
    throws(() => new InvertedIndex({ b: NaN }), "InvIdx b NaN");

    // Empty/punct/stopWords docs
    const inv = new InvertedIndex({ k1: 0, b: 0, stopWords: ["the", "and", "of"], partitionSize: 65536 });
    inv.add(1, "");
    inv.add(2, "!!! ??? ---");
    inv.add(3, "the and of THE");
    ok(inv.size === 3 && inv.docLength(1) === 0 && inv.docLength(2) === 0 && inv.docLength(3) === 0 && inv.termCount === 0,
        "InvIdx empty/punct/stopword docs");
    ok((await inv.search("the")).length === 0, "InvIdx search stopword returns []");
    ok((await inv.search("")).length === 0, "InvIdx search empty returns []");

    // Update same docId 20 times + tombstone churn across 200 docs
    for (let u = 0; u < 20; u++) {
        inv.add(10, `version${u} commonterm alpha${u % 3}`);
    }
    ok(inv.has(10) && inv.docFreq("version19") === 1 && inv.docFreq("version0") === 0 && inv.docFreq("commonterm") === 1,
        "InvIdx 20x same-doc update keeps exact docFreq");

    for (let i = 100; i < 300; i++) {
        inv.add(i, `docword${i} shared group${i % 10} café naïve 日本語`);
    }
    for (let i = 100; i < 250; i++) {
        ok(inv.remove(i) === true, `InvIdx remove ${i}`);
    }
    ok(inv.remove(100) === false, "InvIdx double remove returns false");
    for (let i = 100; i < 200; i++) {
        inv.add(i, `reborn${i} shared group${i % 10}`);
    }
    ok(inv.has(100) && !inv.has(200) && inv.has(250), "InvIdx tombstone churn membership");
    const ghostHits = await inv.search("docword105");
    ok(ghostHits.length === 0, "InvIdx removed doc terms don't match");
    const utf8Hits = await inv.search("café 日本語", { mode: "and", limit: 100 });
    ok(utf8Hits.length === 50, "InvIdx UTF-8 AND hits === 50, got " + utf8Hits.length);

    // 50-term AND / OR / prefix queries + very long token (>128 chars)
    const terms50 = Array.from({ length: 50 }, (_, i) => `term${i}abc`);
    inv.add(9001, terms50.join(" ") + " " + longTok);
    inv.add(9002, terms50.slice(0, 49).join(" "));
    const hAnd = await inv.search(terms50.join(" "), { mode: "and" });
    ok(hAnd.length === 1 && hAnd[0][0] === 9001, "InvIdx 50-term AND matches only 9001");
    const hOr = await inv.search(terms50.join(" "), { mode: "or" });
    ok(hOr.length === 2 && hOr[0][0] === 9001, "InvIdx 50-term OR ranks 9001 first");
    const hPfx = await inv.search([...terms50.slice(0, 49), "term49a"].join(" "), { mode: "and", prefix: true });
    ok(hPfx.length === 1 && hPfx[0][0] === 9001, "InvIdx 50-term last-token prefix AND matches 9001");
    const hLong = await inv.search(longTok);
    ok(hLong.length === 1 && hLong[0][0] === 9001, "InvIdx >128 char token searchable");

    // limit=0, bad limit, bad mode, suggest edge cases
    ok((await inv.search("shared", { limit: 0 })).length === 0, "InvIdx search limit=0");
    await rejects(() => inv.search("shared", { limit: -1 }), "InvIdx search limit=-1");
    await rejects(() => inv.search("shared", { mode: "xor" }), "InvIdx search bad mode");
    const sugEmpty = await inv.suggest("", 5);
    ok(sugEmpty.length <= 5, "InvIdx suggest('') ok");
    ok((await inv.suggest("term", 0)).length === 0, "InvIdx suggest limit=0");
    await rejects(() => inv.suggest("term", -1), "InvIdx suggest limit=-1");
    ok((await inv.suggest("zzz_nonexistent", 5)).length === 0, "InvIdx suggest nonexistent");

    // Persist + readOnly
    const p = mkPath("inv_ro");
    const idisk = new InvertedIndex({ path: p, partitionSize: 65536 });
    idisk.add(1, "quick brown fox").add(2, "quick red dog");
    await idisk.persist();
    ok(await idisk.verify(), "InvIdx verify");
    idisk.close();

    let iClosed = idisk;
    if (isDisk) {
        const iro = InvertedIndex.open({ path: p, readOnly: true });
        ok(iro.size === 2 && (await iro.search("fox")).length === 1, "InvIdx readOnly reads");
        throws(() => iro.add(3, "nope"), "InvIdx readOnly add");
        throws(() => iro.remove(1), "InvIdx readOnly remove");
        iro.close();
        iClosed = iro;
    }
    throws(() => iClosed.has(1), "InvIdx closed has");
    inv.close();
});

// ============================================================================
// 9. Graph
// ============================================================================
await __kitS.section("graph_torture", async () => {
    throws(() => new Graph({ directed: "yes" }), "Graph non-bool directed");
    throws(() => new Graph({ weighted: 1 }), "Graph non-bool weighted");

    // 0-node graph: ALL parameterless analytics + exportCSR + OOB node errors
    const g0 = new Graph({ directed: true, weighted: true });
    ok(g0.nodeCount === 0 && g0.edgeCount === 0, "Graph 0-node counts");
    const csr0 = g0.exportCSR();
    ok(csr0.offsets.length === 1 && csr0.edges.length === 0 && csr0.directed === true, "Graph 0-node exportCSR");
    ok((await g0.topologicalSort()).length === 0, "Graph 0-node topo");
    ok((await g0.stronglyConnectedComponents()).count === 0, "Graph 0-node SCC");
    ok((await g0.weaklyConnectedComponents()).count === 0, "Graph 0-node WCC");
    ok((await g0.pageRank()).length === 0, "Graph 0-node pageRank");
    ok((await g0.louvain()).count === 0, "Graph 0-node louvain");
    ok((await g0.coreNumbers()).length === 0, "Graph 0-node coreNumbers");
    ok((await g0.triangles()).total === 0, "Graph 0-node triangles");
    ok((await g0.bridges()).length === 0, "Graph 0-node bridges");
    ok((await g0.articulationPoints()).length === 0, "Graph 0-node articulationPoints");
    throws(() => g0.neighbors(0), "Graph 0-node neighbors(0) throws");
    await rejects(() => g0.bfs(0), "Graph 0-node bfs(0) rejects");
    await rejects(() => g0.dfs(0), "Graph 0-node dfs(0) rejects");
    await rejects(() => g0.shortestPathTree(0), "Graph 0-node shortestPathTree(0) rejects");
    await rejects(() => g0.shortestPath(0, 0), "Graph 0-node shortestPath(0,0) rejects");
    await rejects(() => g0.maxFlow(0, 0), "Graph 0-node maxFlow(0,0) rejects");
    await rejects(() => g0.dominators(0), "Graph 0-node dominators(0) rejects");
    g0.close();

    // 1-node graph with self-loop
    const g1 = new Graph({ directed: true, weighted: true });
    ok(g1.addNode() === 0, "Graph addNode 0");
    g1.addEdge(0, 0, 5, 1);
    ok(g1.nodeCount === 1 && g1.edgeCount === 1 && g1.hasEdge(0, 0), "Graph 1-node self-loop");
    ok((await g1.bfs(0)).length === 1, "Graph 1-node bfs");
    ok((await g1.dfs(0)).length === 1, "Graph 1-node dfs");
    ok((await g1.shortestPath(0, 0)).dist === 0, "Graph 1-node shortestPath(0,0)");
    await rejects(() => g1.topologicalSort(), "Graph 1-node self-loop topo rejects cycle");
    ok((await g1.stronglyConnectedComponents()).count === 1, "Graph 1-node SCC");
    ok((await g1.weaklyConnectedComponents()).count === 1, "Graph 1-node WCC");
    const pr1 = await g1.pageRank();
    ok(pr1.length === 1 && Number.isFinite(pr1[0]), "Graph 1-node pageRank finite: " + pr1[0]);
    const lv1 = await g1.louvain();
    ok(lv1.communities.length === 1, "Graph 1-node louvain");
    ok((await g1.coreNumbers()).length === 1, "Graph 1-node coreNumbers");
    ok((await g1.triangles()).total === 0, "Graph 1-node triangles === 0");
    ok((await g1.bridges()).length === 0, "Graph 1-node bridges");
    ok((await g1.articulationPoints()).length === 0, "Graph 1-node articulationPoints");
    ok((await g1.dominators(0))[0] === -1, "Graph 1-node dominators root === -1");
    // maxFlow(0, 0) self-sink
    let mfSelfOk = false;
    try {
        const mf = await g1.maxFlow(0, 0);
        mfSelfOk = Number.isFinite(mf.value);
    } catch (e) {
        mfSelfOk = true; // rejecting src==sink is also valid
    }
    ok(mfSelfOk, "Graph 1-node maxFlow(0,0) handled cleanly");
    g1.close();

    // Negative weights, parallel edges, disconnected, typed edges, bad params
    const g = new Graph({ directed: true, weighted: true, partitionSize: 65536 });
    throws(() => g.addEdge(0, 1, NaN), "Graph NaN weight throws");
    throws(() => g.addEdge(0, 1, Infinity), "Graph Infinity weight throws");
    throws(() => g.addEdge(0, 1, 1, -1), "Graph type=-1 throws");
    throws(() => g.addEdge(0, 1, 1, 32), "Graph type=32 throws");
    throws(() => g.addEdge(-1, 0), "Graph node=-1 throws");

    // Parallel edges + typed edges + disconnected component
    g.addEdge(0, 1, 10, 0);
    g.addEdge(0, 1, 2, 1);
    g.addEdge(1, 2, 3, 1);
    g.addEdge(2, 0, 1, 2); // cycle 0->1->2->0
    g.addEdge(3, 4, 7, 0); // disconnected
    ok(g.nodeCount === 5 && g.edgeCount === 5, "Graph auto-grow nodes & parallel edges");
    ok((await g.weaklyConnectedComponents()).count === 2, "Graph WCC === 2");
    ok((await g.stronglyConnectedComponents()).count === 3, "Graph SCC === 3 ({0,1,2}, {3}, {4})");
    await rejects(() => g.topologicalSort(), "Graph cyclic topo rejects");
    const sp02 = await g.shortestPath(0, 2);
    ok(sp02.dist === 5, "Graph parallel edge shortest path picks weight 2+3=5, got " + sp02.dist);
    const sp04 = await g.shortestPath(0, 4);
    ok(sp04.dist === Infinity && sp04.path.length === 0, "Graph disconnected shortestPath is Infinity/[]");
    const bfsT0 = await g.bfs(0, { types: 1 << 0 });
    ok(bfsT0.length === 2 && bfsT0[0] === 0 && bfsT0[1] === 1, "Graph typed BFS filter");
    const bfsNone = await g.bfs(0, { types: 0 });
    ok(bfsNone.length === 1 && bfsNone[0] === 0, "Graph types=0 BFS only src");

    // Negative weight handling in Dijkstra & maxFlow
    const gn = new Graph({ directed: true, weighted: true });
    gn.addEdge(0, 1, -5).addEdge(1, 2, 2);
    await rejects(() => gn.shortestPath(0, 2), "Graph Dijkstra rejects negative weight");
    await rejects(() => gn.shortestPathTree(0), "Graph shortestPathTree rejects negative weight");
    await rejects(() => gn.maxFlow(0, 2), "Graph maxFlow rejects negative capacity");
    gn.close();

    // Parallel edges in undirected graph: double edge (0,1) must NOT be reported as a bridge!
    const gPar = new Graph({ directed: false, weighted: true });
    gPar.addEdge(0, 1, 1).addEdge(0, 1, 2).addEdge(1, 2, 1);
    const parBridges = await gPar.bridges();
    ok(parBridges.length === 2, "Graph parallel edge (0,1) is NOT a bridge (expected 1 bridge = 2 ints, got " + parBridges.length + ")");
    gPar.close();

    // Asymmetric pageRank damping=-1 must reject or never produce negative rank
    const gAsym = new Graph({ directed: true });
    gAsym.addEdge(0, 1).addEdge(1, 2);
    let negPrOk = false;
    try {
        const prNeg = await gAsym.pageRank({ damping: -1 });
        negPrOk = prNeg.every((x) => x >= 0 && Number.isFinite(x));
    } catch (e) { negPrOk = true; }
    ok(negPrOk, "Graph pageRank({ damping: -1 }) rejects or produces non-negative ranks");
    gAsym.close();

    // Louvain resolution=-1 must reject (not return modularity > 1)
    let negResOk = false;
    try {
        const lvNeg = await g.louvain({ resolution: -1 });
        negResOk = lvNeg.modularity >= -1 && lvNeg.modularity <= 1;
    } catch (e) { negResOk = true; }
    ok(negResOk, "Graph louvain({ resolution: -1 }) rejects or keeps modularity in [-1, 1]");

    // Weird pageRank & louvain opts (check whether invalid opts throw or produce NaN!)
    for (const [label, fn] of [
        ["pageRank damping=-1", () => g.pageRank({ damping: -1 })],
        ["pageRank damping=2", () => g.pageRank({ damping: 2 })],
        ["pageRank damping=NaN", () => g.pageRank({ damping: NaN })],
        ["pageRank tolerance=-1", () => g.pageRank({ tolerance: -1 })],
        ["pageRank maxIterations=0", () => g.pageRank({ maxIterations: 0 })],
        ["louvain resolution=-1", () => g.louvain({ resolution: -1 })],
        ["louvain threshold=NaN", () => g.louvain({ threshold: NaN })],
    ]) {
        let okRes = false;
        try {
            const r = await fn();
            // If it doesn't reject, check it didn't produce NaNs
            if (r instanceof Float64Array) {
                okRes = r.every((x) => Number.isFinite(x));
                if (!okRes) print(`  NOTE: ${label} returned NaN/Inf without rejecting!`);
            } else {
                okRes = Number.isFinite(r.modularity);
                if (!okRes) print(`  NOTE: ${label} returned NaN/Inf modularity without rejecting!`);
            }
        } catch (e) {
            okRes = true;
        }
        ok(okRes, `Graph ${label} rejects or returns finite`);
    }

    // Undirected graph + persist + readOnly + exportCSR
    const p = mkPath("graph_ro");
    const gu = new Graph({ path: p, directed: false, weighted: true, partitionSize: 65536 });
    gu.addEdge(0, 1, 4).addEdge(1, 2, 5).addEdge(2, 0, 6).addEdge(2, 3, 2);
    const csr = gu.exportCSR();
    ok(csr.directed === false && csr.weights.length === csr.edges.length, "Graph undirected exportCSR");
    ok((await gu.triangles()).total === 1, "Graph undirected 1 triangle");
    ok((await gu.bridges()).length === 2, "Graph undirected 1 bridge (2 ints)");
    ok((await gu.articulationPoints()).length === 1 && (await gu.articulationPoints())[0] === 2, "Graph undirected AP=2");
    await gu.persist();
    ok(await gu.verify(), "Graph verify");
    gu.close();

    let gClosed = gu;
    if (isDisk) {
        const gro = Graph.open({ path: p, readOnly: true });
        ok(gro.nodeCount === 4 && gro.edgeCount === 4 && gro.hasEdge(3, 2), "Graph readOnly reopen");
        throws(() => gro.addNode(), "Graph readOnly addNode");
        throws(() => gro.addEdge(0, 3), "Graph readOnly addEdge");
        gro.close();
        gClosed = gro;
    }
    throws(() => gClosed.neighbors(0), "Graph closed neighbors");
    g.close();
});

// ============================================================================
// 10. LRU
// ============================================================================
await __kitS.section("lru_torture", async () => {
    throws(() => new LRU(), "LRU missing capacity");
    throws(() => new LRU(10), "LRU positional capacity rejected");
    for (const bad of [0, -1, 1.5, NaN, Infinity, 16777217, "10"]) {
        throws(() => new LRU({ capacity: bad }), `LRU bad capacity ${String(bad)}`);
    }
    throws(() => new LRU({ capacity: 10, ttlMs: 0 }), "LRU ttlMs=0");
    throws(() => new LRU({ capacity: 10, ttlMs: -5 }), "LRU ttlMs=-5");
    throws(() => new LRU({ capacity: 10, ttlMs: NaN }), "LRU ttlMs=NaN");
    throws(() => new LRU({ capacity: 10, ttlMs: Infinity }), "LRU ttlMs=Infinity");
    throws(() => new LRU({ capacity: 10, maxSize: -1 }), "LRU maxSize=-1");
    throws(() => new LRU({ capacity: 10, maxSize: 1.5 }), "LRU maxSize=1.5");
    throws(() => new LRU({ capacity: 10, maxSize: NaN }), "LRU maxSize=NaN");

    // Capacity 1 churn
    const l1 = new LRU({ capacity: 1, partitionSize: 65536 });
    for (let i = 0; i < 200; i++) l1.put("k" + i, i);
    ok(l1.size === 1 && l1.get("k199") === 199 && l1.get("k0") === undefined, "LRU cap=1 churn");
    ok(l1.cacheStats.evictions === 199, "LRU cap=1 evictions === 199, got " + l1.cacheStats.evictions);
    l1.close();

    // maxSize eviction with entry size > maxSize
    const ls = new LRU({ capacity: 10, maxSize: 10 });
    ls.set("a", 1, { size: 6 }).set("b", 2, { size: 4 });
    ok(ls.calculatedSize === 10 && ls.size === 2, "LRU maxSize full");
    ls.set("a", 99, { size: 15 }); // > maxSize: must NOT be stored AND must drop old "a"!
    ok(!ls.has("a") && ls.size === 1 && ls.calculatedSize === 4, "LRU entry > maxSize drops existing");
    ls.set("c", 3, { size: 8 }); // evicts "b"
    ok(ls.size === 1 && ls.has("c") && !ls.has("b") && ls.calculatedSize === 8, "LRU maxSize evicts LRU tail");
    ls.close();

    // TTL + allowStale + updateAgeOnGet + purgeExpired
    const lt = new LRU({ capacity: 10, ttlMs: 40, allowStale: true, updateAgeOnGet: true });
    lt.put("k1", "v1");
    lt.set("k2", "v2", { ttl: 0 }); // infinite TTL
    ok(lt.getRemainingTTL("k2") === Infinity, "LRU ttl=0 remainingTTL === Infinity");
    ok(lt.getRemainingTTL("missing") === 0, "LRU missing remainingTTL === 0");
    await sleep(60);
    ok(lt.has("k1") === false, "LRU expired has() === false");
    ok(lt.peek("k1") === "v1", "LRU allowStale peek returns stale without deleting");
    ok(lt.get("k1") === "v1", "LRU allowStale get returns stale once");
    ok(lt.get("k1") === undefined, "LRU allowStale second get returns undefined");
    lt.setWithTTL("k3", "v3", 30);
    await sleep(50);
    ok(lt.purgeExpired() === 1 && !lt.has("k3") && lt.has("k2"), "LRU purgeExpired");
    lt.close();

    // Key types: BigInt boundaries, string > 14B, NUL, distinct types, -0 vs +0, NaN
    const lk = new LRU({ capacity: 50, partitionSize: 65536 });
    const I64_MIN = -(1n << 63n);
    const I64_MAX = (1n << 63n) - 1n;
    const U64_MAX = (1n << 64n) - 1n;
    lk.put(1, "num1").put("1", "str1").put(1n, "big1");
    ok(lk.size === 3 && lk.get(1) === "num1" && lk.get("1") === "str1" && lk.get(1n) === "big1",
        "LRU number/string/bigint keys distinct");
    lk.put(-1n, "neg1").put(0n, "zeroN").put(I64_MIN, "i64min").put(I64_MAX, "i64max").put(1n << 63n, "u63").put(U64_MAX, "u64max");
    ok(lk.get(-1n) === "neg1" && lk.get(0n) === "zeroN" && lk.get(I64_MIN) === "i64min" &&
       lk.get(I64_MAX) === "i64max" && lk.get(1n << 63n) === "u63" && lk.get(U64_MAX) === "u64max",
       "LRU BigInt int64/uint64 boundaries");
    throws(() => lk.put(1n << 64n, "oob"), "LRU BigInt 2^64 throws");
    throws(() => lk.put(I64_MIN - 1n, "oob"), "LRU BigInt < -2^63 throws");

    const longKey = "long_key_exceeds_14_bytes_\0_end";
    lk.put(longKey, "longVal").put("", "emptyKeyVal");
    ok(lk.get(longKey) === "longVal" && lk.get("") === "emptyKeyVal", "LRU >14B + NUL + empty string keys");

    // -0 vs +0 key bug probe!
    lk.put(-0, "negZero");
    lk.put(0, "posZero");
    ok(lk.get(0) === "posZero", "LRU put(-0) then put(0) -> get(0) === 'posZero' (got " + lk.get(0) + ")");
    ok(lk.get(-0) === "posZero", "LRU get(-0) === 'posZero' (got " + lk.get(-0) + ")");

    // NaN key probe!
    lk.put(NaN, "nan1");
    lk.put(NaN, "nan2");
    ok(lk.get(NaN) === "nan2", "LRU NaN key lookup === 'nan2' (got " + lk.get(NaN) + ")");
    lk.close();

    // Sub-ms TTL must reject (never silently truncate to 0 = infinite TTL)
    throws(() => new LRU({ capacity: 5, ttlMs: 0.5 }), "LRU ttlMs=0.5 rejects instead of silent infinite TTL");
    const lSub = new LRU({ capacity: 5 });
    throws(() => lSub.setWithTTL("b", 2, 0.5), "LRU setWithTTL(0.5) rejects instead of silent infinite TTL");
    lSub.close();

    // Huge 1e30 TTL / maxSize (triggers UBSan float-to-uint64 UB + immediate expiration wrap!)
    throws(() => new LRU({ capacity: 5, ttlMs: 1e30 }), "LRU ttlMs=1e30 must reject (not float-to-u64 UB)");
    throws(() => new LRU({ capacity: 5, maxSize: 1e30 }), "LRU maxSize=1e30 must reject (not float-to-u64 UB)");
    const lHuge = new LRU({ capacity: 5 });
    throws(() => lHuge.set("a", 1, { ttl: 1e30 }), "LRU.set ttl=1e30 must reject (not UB + wrap)");
    throws(() => lHuge.setWithTTL("a", 1, 1e30), "LRU.setWithTTL 1e30 must reject (not UB + wrap)");
    throws(() => lHuge.set("b", 2, { size: 1.9 }), "LRU.set fractional size=1.9 must reject");
    lHuge.close();

    // Re-entrant clear() inside value getter corrupts LRU when key is >14B or BigInt!
    {
        const lRe = new LRU({ capacity: 10, partitionSize: 65536 });
        let reClean = true;
        try {
            lRe.put("long_key_over_14_bytes_reent", {
                get x() {
                    lRe.clear();
                    for (let i = 0; i < 20; i++) lRe.put("filler_long_key_" + i, "V".repeat(500));
                    return 1;
                }
            });
            lRe.keys(); // must NOT throw corruption error!
        } catch (e) {
            reClean = false;
        }
        ok(reClean, "LRU re-entrant clear() in value getter must NOT corrupt store");
        lRe.close();
    }

    // Persist + readOnly reopen (get is non-mutating fallback, writes throw!)
    const p = mkPath("lru_ro");
    const ld = new LRU({ capacity: 10, path: p, partitionSize: 65536 });
    ld.put("a", 1).put("b", 2);
    await ld.compact();
    await ld.persist();
    ok(await ld.verify(), "LRU verify");
    ld.close();

    let lClosed = ld;
    if (isDisk) {
        const lro = LRU.open({ path: p, readOnly: true });
        ok(lro.peek("a") === 1 && lro.has("b") && lro.entries().length === 2 && lro.rentries().length === 2, "LRU readOnly peek/entries");
        ok(lro.get("a") === 1 && lro.entries()[0][0] === "b", "LRU readOnly get returns value without mutating MRU order");
        throws(() => lro.put("c", 3), "LRU readOnly put throws");
        throws(() => lro.set("c", 3), "LRU readOnly set throws");
        throws(() => lro.setWithTTL("c", 3, 100), "LRU readOnly setWithTTL throws");
        throws(() => lro.delete("a"), "LRU readOnly delete throws");
        throws(() => lro.purgeExpired(), "LRU readOnly purgeExpired throws");
        throws(() => lro.clear(), "LRU readOnly clear throws");
        lro.close();
        lClosed = lro;
    }
    throws(() => lClosed.peek("a"), "LRU closed peek throws");
});

// ============================================================================
// 11. Multiset
// ============================================================================
await __kitS.section("multiset_torture", async () => {
    const ms = new Multiset({ partitionSize: 65536 });
    ok(ms.size === 0 && ms.totalSize === 0 && ms.count("x") === 0 && !ms.has("x"), "Multiset empty");

    // Empty string, NUL bytes, huge string
    ms.add("", 3);
    ms.add("a\0b", 2);
    ms.add("a\0c", 5);
    const huge = "H".repeat(50000);
    ms.add(huge, 1);
    ok(ms.size === 4 && ms.totalSize === 11 && ms.count("") === 3 && ms.count("a\0b") === 2 && ms.count(huge) === 1,
        "Multiset empty/NUL/50KB");

    // Validation
    for (const bad of [-1, 1.5, NaN, Infinity, -Infinity, "2"]) {
        throws(() => ms.add("x", bad), `Multiset.add(${String(bad)}) throws`);
        throws(() => ms.remove("x", bad), `Multiset.remove(${String(bad)}) throws`);
        throws(() => ms.setCount("x", bad), `Multiset.setCount(${String(bad)}) throws`);
    }

    // setCount(k, 0) deletes key; remove > count deletes without underflow
    ms.setCount("a\0b", 0);
    ok(!ms.has("a\0b") && ms.size === 3 && ms.totalSize === 9, "Multiset setCount(0) removes");
    ms.add("temp", 0);
    ok(!ms.has("temp") && ms.size === 3, "Multiset add(newKey, 0) does not insert");
    const rem = ms.remove("a\0c", 100);
    ok(rem === 0 && !ms.has("a\0c") && ms.size === 2 && ms.totalSize === 4, "Multiset remove > count");
    ok(ms.elementSet().length === 2 && ms.entrySet().length === 2, "Multiset elementSet/entrySet");

    // Huge count overflow check
    ms.clear();
    ms.add("big", Number.MAX_SAFE_INTEGER);
    ok(ms.count("big") === Number.MAX_SAFE_INTEGER && ms.totalSize === Number.MAX_SAFE_INTEGER, "Multiset MAX_SAFE_INTEGER");
    ms.clear();

    // Persist + readOnly
    const p = mkPath("ms_ro");
    const msd = new Multiset({ path: p, partitionSize: 65536 });
    msd.add("x", 4);
    msd.add("y\0z", 2);
    await msd.compact();
    await msd.persist();
    ok(await msd.verify(), "Multiset verify");
    msd.close();

    let msClosed = msd;
    if (isDisk) {
        const msro = Multiset.open({ path: p, readOnly: true });
        ok(msro.size === 2 && msro.totalSize === 6 && msro.count("y\0z") === 2,
            `Multiset readOnly reads (size=${msro.size}, total=${msro.totalSize}, yz=${msro.count("y\0z")})`);
        throws(() => msro.add("x", 1), "Multiset readOnly add");
        throws(() => msro.remove("x", 1), "Multiset readOnly remove");
        throws(() => msro.setCount("x", 1), "Multiset readOnly setCount");
        throws(() => msro.delete("x"), "Multiset readOnly delete");
        throws(() => msro.clear(), "Multiset readOnly clear");
        msro.close();
        msClosed = msro;
    }
    throws(() => msClosed.count("x"), "Multiset closed count");
    ms.close();
});

// ============================================================================
// 12. Multimap
// ============================================================================
await __kitS.section("multimap_torture", async () => {
    const mm = new Multimap({ partitionSize: 65536 });
    ok(mm.size === 0 && mm.keyCount === 0 && mm.count("x") === 0 && mm.get("x").length === 0, "Multimap empty");

    // Empty string, NUL bytes, huge values
    const bigVal = "V".repeat(50000);
    mm.put("", "e0").put("a\0b", bigVal).put("a\0c", { nested: [1, 2] });
    ok(mm.size === 3 && mm.keyCount === 3 && mm.get("a\0b")[0] === bigVal && mm.get("a\0c")[0].nested[1] === 2,
        "Multimap empty/NUL/50KB");

    // removeAt: single element chain
    ok(mm.removeAt("", 0) === "e0" && mm.count("") === 0 && mm.keyCount === 2 && mm.size === 2,
        "Multimap removeAt single-element chain deletes key");

    // removeAt: head, middle, tail, OOB, negative
    mm.put("c", "v0").put("c", "v1").put("c", "v2").put("c", "v3").put("c", "v4");
    ok(mm.removeAt("c", -1) === undefined, "Multimap removeAt(-1)");
    ok(mm.removeAt("c", 99) === undefined, "Multimap removeAt(99)");
    ok(mm.removeAt("c", 2) === "v2", "Multimap removeAt middle");
    ok(mm.removeAt("c", 0) === "v0", "Multimap removeAt head");
    ok(mm.removeAt("c", 2) === "v4", "Multimap removeAt tail");
    const rem = mm.get("c");
    ok(rem.length === 2 && rem[0] === "v1" && rem[1] === "v3", "Multimap chain intact: " + rem.join(","));

    // Adversarial removeAt indices: NaN, 2**32, "abc" (must NOT silently remove index 0!)
    const countBefore = mm.count("c");
    let badIdxSilentDelete = false;
    try {
        const r = mm.removeAt("c", NaN);
        if (r !== undefined || mm.count("c") !== countBefore) badIdxSilentDelete = true;
    } catch (e) { /* throwing is good */ }
    ok(!badIdxSilentDelete, "Multimap removeAt('c', NaN) must NOT silently delete index 0");

    const countBefore2 = mm.count("c");
    let wrapDelete = false;
    try {
        const r = mm.removeAt("c", 4294967296);
        if (r !== undefined || mm.count("c") !== countBefore2) wrapDelete = true;
    } catch (e) { /* throwing is good */ }
    ok(!wrapDelete, "Multimap removeAt('c', 2^32) must NOT wrap to index 0 and delete");

    ok(mm.delete("c") === mm.count("c") || mm.count("c") === 0, "Multimap delete");
    ok(mm.keys().length === 2 && mm.entries().length === 2, "Multimap keys/entries");

    // Persist + readOnly
    const p = mkPath("mm_ro");
    const mmd = new Multimap({ path: p, partitionSize: 65536 });
    mmd.put("k", 1).put("k", 2);
    await mmd.compact();
    await mmd.persist();
    ok(await mmd.verify(), "Multimap verify");
    mmd.close();

    let mmClosed = mmd;
    if (isDisk) {
        const mmro = Multimap.open({ path: p, readOnly: true });
        ok(mmro.size === 2 && mmro.get("k").length === 2, "Multimap readOnly reads");
        throws(() => mmro.put("k", 3), "Multimap readOnly put");
        throws(() => mmro.delete("k"), "Multimap readOnly delete");
        throws(() => mmro.removeAt("k", 0), "Multimap readOnly removeAt");
        mmro.close();
        mmClosed = mmro;
    }
    throws(() => mmClosed.get("k"), "Multimap closed get");
    mm.close();
});

// ============================================================================
// 13. BiMap
// ============================================================================
await __kitS.section("bimap_torture", async () => {
    const bm = new BiMap({ partitionSize: 65536 });
    ok(bm.size === 0 && bm.get("a") === undefined && bm.keyOf("a") === undefined, "BiMap empty");

    // Empty, NUL, self-mapping, >14B ref strings
    const longK = "long_key_over_14_bytes_\0_k";
    const longV = "long_val_over_14_bytes_\0_v";
    bm.set("", "emptyV").set("a\0b", "c\0d").set("same", "same").set(longK, longV);
    ok(bm.size === 4 && bm.get("") === "emptyV" && bm.keyOf("emptyV") === "", "BiMap empty key");
    ok(bm.get("a\0b") === "c\0d" && bm.keyOf("c\0d") === "a\0b", "BiMap NUL");
    ok(bm.get("same") === "same" && bm.keyOf("same") === "same", "BiMap self-mapping");
    ok(bm.get(longK) === longV && bm.keyOf(longV) === longK, "BiMap >14B ref strings");

    // Duplicate value conflict vs forceSet
    bm.set("k1", "v1").set("k2", "v2");
    throws(() => bm.set("k3", "v1"), "BiMap.set duplicate value throws");
    ok(!bm.has("k3") && bm.get("k1") === "v1" && bm.keyOf("v1") === "k1", "BiMap failed set leaves state intact");
    // Same key + same value is idempotent
    bm.set("k1", "v1");
    ok(bm.size === 6, "BiMap idempotent set");
    // forceSet(k1, v2) must evict k2 AND old v1!
    bm.forceSet("k1", "v2");
    ok(bm.size === 5 && bm.get("k1") === "v2" && bm.keyOf("v2") === "k1" &&
       !bm.has("k2") && !bm.hasValue("v1") && bm.keyOf("v1") === undefined,
       "BiMap forceSet(k1, v2) evicts k2 & v1 cleanly");
    ok(bm.deleteValue("v2") === true && !bm.has("k1") && !bm.hasValue("v2") && bm.size === 4, "BiMap deleteValue");
    ok(bm.entries().length === 4 && bm.inverseEntries().length === 4, "BiMap entries & inverseEntries count");
    bm.clear();
    ok(bm.size === 0, "BiMap clear");

    // Persist + readOnly
    const p = mkPath("bm_ro");
    const bmd = new BiMap({ path: p, partitionSize: 65536 });
    bmd.set("u1", "alice").set("u2", "bob");
    await bmd.compact();
    await bmd.persist();
    ok(await bmd.verify(), "BiMap verify");
    bmd.close();

    let bmClosed = bmd;
    if (isDisk) {
        const bmro = BiMap.open({ path: p, readOnly: true });
        ok(bmro.size === 2 && bmro.keyOf("alice") === "u1", "BiMap readOnly reads");
        throws(() => bmro.set("u3", "carol"), "BiMap readOnly set");
        throws(() => bmro.forceSet("u3", "alice"), "BiMap readOnly forceSet");
        throws(() => bmro.delete("u1"), "BiMap readOnly delete");
        throws(() => bmro.deleteValue("alice"), "BiMap readOnly deleteValue");
        throws(() => bmro.clear(), "BiMap readOnly clear");
        bmro.close();
        bmClosed = bmro;
    }
    throws(() => bmClosed.get("u1"), "BiMap closed get");
    bm.close();
});

// ============================================================================
// 14. Table
// ============================================================================
await __kitS.section("table_torture", async () => {
    const tbl = new Table({ partitionSize: 65536 });
    ok(tbl.size === 0 && tbl.cells().length === 0, "Table empty");

    // Key-encoding collision attack!
    tbl.put("a\0b", "c", 1);
    tbl.put("a", "b\0c", 2);
    tbl.put("a:b", "c", 3);
    tbl.put("a", "b:c", 4);
    tbl.put("a|b", "c", 5);
    tbl.put("a", "b|c", 6);
    tbl.put("", "abc", 7);
    tbl.put("abc", "", 8);
    tbl.put("", "", 9);
    ok(tbl.size === 9, "Table no separator/NUL key collisions: size=" + tbl.size);
    ok(tbl.get("a\0b", "c") === 1 && tbl.get("a", "b\0c") === 2, "Table NUL collision distinct");
    ok(tbl.get("a:b", "c") === 3 && tbl.get("a", "b:c") === 4, "Table colon collision distinct");
    ok(tbl.get("a|b", "c") === 5 && tbl.get("a", "b|c") === 6, "Table pipe collision distinct");
    ok(tbl.get("", "abc") === 7 && tbl.get("abc", "") === 8 && tbl.get("", "") === 9, "Table empty row/col distinct");
    ok(tbl.row("a").length === 3 && tbl.column("c").length === 3 && tbl.cells().length === 9, "Table row/col/cells exact");

    // >256B row/col heap key path + 50KB value
    const longRow = "R".repeat(300);
    const longCol = "C".repeat(300);
    const bigVal = "T".repeat(50000);
    tbl.put(longRow, longCol, bigVal);
    ok(tbl.get(longRow, longCol) === bigVal && tbl.has(longRow, longCol), "Table >256B key + 50KB value");
    ok(tbl.delete(longRow, longCol) === true && !tbl.has(longRow, longCol), "Table delete");
    tbl.clear();
    ok(tbl.size === 0, "Table clear");

    // Persist + readOnly
    const p = mkPath("tbl_ro");
    const tbld = new Table({ path: p, partitionSize: 65536 });
    tbld.put("r1", "c1", { v: 42 });
    await tbld.compact();
    await tbld.persist();
    ok(await tbld.verify(), "Table verify");
    tbld.close();

    let tblClosed = tbld;
    if (isDisk) {
        const tblro = Table.open({ path: p, readOnly: true });
        ok(tblro.size === 1 && tblro.get("r1", "c1").v === 42, "Table readOnly reads");
        throws(() => tblro.put("r2", "c2", 1), "Table readOnly put");
        throws(() => tblro.delete("r1", "c1"), "Table readOnly delete");
        throws(() => tblro.clear(), "Table readOnly clear");
        tblro.close();
        tblClosed = tblro;
    }
    throws(() => tblClosed.get("r1", "c1"), "Table closed get");
    tbl.close();
});

// ============================================================================
// 15. ConsistentHash
// ============================================================================
await __kitS.section("consistent_hash_torture", async () => {
    for (const bad of [0, -1, 1001, 1.5, NaN, Infinity, "10"]) {
        throws(() => new ConsistentHash({ replicas: bad }), `CH bad replicas ${String(bad)}`);
    }
    // Static jump validation
    for (const bad of [0, -1, 1.5, NaN, Infinity, 2147483648, "5"]) {
        throws(() => ConsistentHash.jump("key", bad), `CH.jump bad buckets ${String(bad)}`);
    }
    ok(ConsistentHash.jump("", 1) === 0 && ConsistentHash.jump("a\0b", 100) < 100, "CH.jump valid");

    // 0 nodes
    const ch = new ConsistentHash({ replicas: 16, seed: 42n, partitionSize: 65536 });
    ok(ch.size === 0 && ch.points === 0 && ch.replicas === 16, "CH empty getters");
    ok(ch.get("k") === undefined, "CH 0-node get === undefined");
    ok(ch.getN("k", 3).length === 0, "CH 0-node getN === []");
    ok((await ch.getMany([])).length === 0, "CH getMany([]) === empty Uint32Array");
    const gm0 = await ch.getMany(["a", "b"]);
    ok(gm0.length === 2, "CH 0-node getMany returns Uint32Array of len 2");

    // addNode / duplicate / weight bounds / removeNode
    throws(() => ch.addNode("n1", 0), "CH weight=0");
    throws(() => ch.addNode("n1", -1), "CH weight=-1");
    throws(() => ch.addNode("n1", 1001), "CH weight=1001");
    throws(() => ch.addNode("n1", 1.5), "CH weight=1.5");
    ch.addNode("n1", 1).addNode("n2", 2).addNode("n3", 1);
    ok(ch.size === 3 && ch.points === 64, "CH 3 nodes, 64 points");
    ch.addNode("n1", 3); // duplicate update
    ok(ch.size === 3 && ch.points === 96, "CH duplicate addNode updates weight cleanly");
    ok(ch.getN("k", 0).length === 0, "CH getN(0)");
    throws(() => ch.getN("k", -1), "CH getN(-1) throws");
    const allN = ch.getN("k", 100);
    ok(allN.length === 3 && new Set(allN).size === 3, "CH getN(n > nodeCount) returns all distinct nodes");

    // Adversarial getN(k, NaN) and getN(k, 2^32+1)
    let badGetN = false;
    try {
        const r = ch.getN("k", NaN);
        if (r.length === 0) badGetN = true; // silently accepted NaN instead of throwing!
    } catch (e) { /* throwing is expected */ }
    ok(!badGetN, "CH getN('k', NaN) should reject NaN rather than silently returning []");

    let wrapGetN = false;
    try {
        const r = ch.getN("k", 4294967297); // 2^32 + 1 -> wraps to 1 via JS_ToInt32!
        if (r.length === 1) wrapGetN = true;
    } catch (e) { /* throwing is expected */ }
    ok(!wrapGetN, "CH getN('k', 2^32+1) must NOT wrap to 1 via Int32 truncation");

    // Remove missing & remove all
    ok(ch.removeNode("missing") === false, "CH removeNode missing");
    ok(ch.removeNode("n1") && ch.removeNode("n2") && ch.removeNode("n3"), "CH remove all nodes");
    ok(ch.size === 0 && ch.points === 0 && ch.get("k") === undefined, "CH empty after removing all");

    // Persist + readOnly
    const p = mkPath("ch_ro");
    const chd = new ConsistentHash({ path: p, replicas: 32, partitionSize: 65536 });
    chd.addNode("s1").addNode("s2");
    await chd.compact();
    await chd.persist();
    ok(await chd.verify(), "CH verify");
    chd.close();

    let chClosed = chd;
    if (isDisk) {
        const chro = ConsistentHash.open({ path: p, readOnly: true });
        ok(chro.size === 2 && chro.hasNode("s1") && chro.get("foo") !== undefined, "CH readOnly reads");
        throws(() => chro.addNode("s3"), "CH readOnly addNode");
        throws(() => chro.removeNode("s1"), "CH readOnly removeNode");
        throws(() => chro.clear(), "CH readOnly clear");
        chro.close();
        chClosed = chro;
    }
    throws(() => chClosed.get("foo"), "CH closed get");
    ch.close();
});

// ============================================================================
// 16. TopK
// ============================================================================
await __kitS.section("topk_torture", async () => {
    throws(() => new TopK(), "TopK missing k");
    throws(() => new TopK(5), "TopK positional k rejected");
    for (const bad of [0, -1, 1.5, NaN, Infinity, 1048577, "5"]) {
        throws(() => new TopK({ k: bad }), `TopK bad k ${String(bad)}`);
    }

    // k = 1
    const tk1 = new TopK({ k: 1 });
    ok(tk1.add("a", 5) === undefined && tk1.size === 1 && tk1.count("a") === 5, "TopK k=1 first add");
    const ev = tk1.add("b", 10);
    ok(ev === "a" && tk1.has("b") && !tk1.has("a") && tk1.count("b") === 15 && tk1.error("b") === 5,
        "TopK k=1 eviction + error tracking");
    tk1.close();

    // Bad n validation
    const tk = new TopK({ k: 20, partitionSize: 65536 });
    for (const bad of [0, -1, 1.5, NaN, Infinity, -Infinity, "5"]) {
        throws(() => tk.add("x", bad), `TopK.add(${String(bad)}) throws`);
    }
    // 2^53 count
    const tkBig = new TopK({ k: 5 });
    tkBig.add("huge", Number.MAX_SAFE_INTEGER);
    ok(tkBig.count("huge") === Number.MAX_SAFE_INTEGER && tkBig.total === Number.MAX_SAFE_INTEGER, "TopK 2^53-1 count");
    tkBig.close();

    // Heavy-hitter churn across 5000 distinct keys
    const hot = ["HOT_0", "HOT_1", "HOT_2", "HOT_3", "HOT_4"];
    for (let i = 0; i < 5000; i++) {
        tk.add("noise_" + i, 1);
        if (i % 10 === 0) tk.add(hot[Math.floor(i / 10) % 5], 5);
    }
    ok(tk.size === 20 && tk.total === 5000 + 500 * 5, "TopK 5000-key churn size & total");
    const lst = tk.list();
    ok(lst.length === 20, "TopK list length === 20");
    let sorted = true;
    for (let i = 1; i < lst.length; i++) if (lst[i][1] > lst[i - 1][1]) sorted = false;
    ok(sorted, "TopK list descending sorted");
    const top5Keys = new Set(lst.slice(0, 5).map((x) => x[0]));
    ok(hot.every((h) => top5Keys.has(h)), "TopK all 5 heavy hitters in top 5");

    // 1e30 count (float-to-uint64 UB in TopK.add & TopK.addMany!)
    const tkUb = new TopK({ k: 5 });
    throws(() => tkUb.add("ovf", 1e30), "TopK.add('ovf', 1e30) must reject (not float-to-u64 UB)");
    await rejects(() => tkUb.addMany(["ovf"], [1e30]), "TopK.addMany(['ovf'], [1e30]) must reject (not float-to-u64 UB)");
    tkUb.close();

    // Empty addMany / countMany / hasMany + mismatches
    await tk.addMany([]);
    ok((await tk.countMany([])).length === 0, "TopK countMany([])");
    ok((await tk.hasMany([])).length === 0, "TopK hasMany([])");
    await rejects(() => tk.addMany(["a", "b"], [1]), "TopK addMany mismatched lengths");
    await rejects(() => tk.addMany(["a"], [0]), "TopK addMany count=0");
    await rejects(() => tk.addMany(["a"], [NaN]), "TopK addMany count=NaN");
    await tk.addMany(["batchA", "batchB"], new Float64Array([1000, 2000]));
    const cm = await tk.countMany(["batchB", "batchA", "not_present"]);
    const hm = await tk.hasMany(["batchB", "not_present"]);
    ok(cm[0] >= 2000 && cm[1] >= 1000 && cm[2] === 0 && hm[0] === 1 && hm[1] === 0, "TopK batch ops");

    // Merge: self, mismatched k, populated
    const tkA = new TopK({ k: 5 });
    const tkB = new TopK({ k: 5 });
    const tkDiffK = new TopK({ k: 10 });
    tkA.add("x", 10);
    tkA.add("y", 5);
    tkB.add("x", 7);
    tkB.add("z", 20);
    throws(() => tkA.merge(tkA), "TopK self-merge throws");
    throws(() => tkA.merge(tkDiffK), "TopK mismatched k merge throws");
    tkA.merge(tkB);
    ok(tkA.total === 42 && tkA.count("x") === 17 && tkA.count("z") === 20, "TopK merge sums counts & total");
    tkA.close(); tkB.close(); tkDiffK.close();

    // Persist + readOnly
    const p = mkPath("tk_ro");
    const tkd = new TopK({ k: 5, path: p, partitionSize: 65536 });
    tkd.add("a", 10);
    tkd.add("b", 20);
    await tkd.compact();
    await tkd.persist();
    ok(await tkd.verify(), "TopK verify");
    tkd.close();

    let tkClosed = tkd;
    if (isDisk) {
        const tkro = TopK.open({ path: p, readOnly: true });
        ok(tkro.size === 2 && tkro.count("b") === 20, "TopK readOnly reads");
        throws(() => tkro.add("c", 1), "TopK readOnly add");
        await rejects(() => tkro.addMany(["c"]), "TopK readOnly addMany");
        throws(() => tkro.merge(tk), "TopK readOnly merge");
        throws(() => tkro.clear(), "TopK readOnly clear");
        tkro.close();
        tkClosed = tkro;
    }
    throws(() => tkClosed.count("b"), "TopK closed count");
    tk.close();
});

// ============================================================================
// 17. Cross-cutting: Hostile Values, Concurrency, Cycles, Symbols, Proxies
// ============================================================================
await __kitS.section("cross_cutting_hostile_and_concurrency", async () => {
    const cyc = {}; cyc.self = cyc;
    const cycArr = []; cycArr.push(cycArr);
    let deep = {};
    let cur = deep;
    for (let i = 0; i < 70; i++) { cur.n = {}; cur = cur.n; }
    class Custom {}
    const badVals = [
        () => {},
        Symbol("s"),
        cyc,
        cycArr,
        deep,
        new Int32Array([1, 2]),
        new Map(),
        new Set(),
        new Custom(),
        { get boom() { throw new Error("getter boom"); } },
    ];
    const xa = new XArray();
    const lru = new LRU({ capacity: 20 });
    const pt = new PatriciaTrie();
    const mm = new Multimap();
    const tbl = new Table();
    for (let i = 0; i < badVals.length; i++) {
        const v = badVals[i];
        throws(() => xa.set(i, v), `XArray rejects badVal[${i}]`);
        throws(() => lru.put("k" + i, v), `LRU rejects badVal[${i}]`);
        throws(() => pt.set("k" + i, v), `PatriciaTrie rejects badVal[${i}]`);
        throws(() => mm.put("k" + i, v), `Multimap rejects badVal[${i}]`);
        throws(() => tbl.put("r", "c" + i, v), `Table rejects badVal[${i}]`);
    }

    // Valid special float values (triggers UBSan in mds_js_to_dval: int64_t iv = (int64_t)d before range check!)
    xa.set(10, NaN).set(11, Infinity).set(12, -Infinity).set(13, -0).set(14, 1e30);
    ok(Number.isNaN(xa.get(10)) && xa.get(11) === Infinity && xa.get(12) === -Infinity &&
       Object.is(xa.get(13), -0) && xa.get(14) === 1e30,
       "XArray special float values roundtrip (NaN/±Inf/-0/1e30)");

    // Re-entrant close() inside hostile getter/toString throws cleanly without UAF
    {
        const xaRe = new XArray();
        throws(() => xaRe.set(1, { get x() { xaRe.close(); return 1; } }), "XArray re-entrant close in getter throws");
        if (!xaRe.closed) xaRe.close();
        const lruRe = new LRU({ capacity: 5 });
        throws(() => lruRe.put("k", { get x() { lruRe.close(); return 1; } }), "LRU re-entrant close in getter throws");
        if (!lruRe.closed) lruRe.close();
        const ptRe = new PatriciaTrie();
        throws(() => ptRe.set("k", { get x() { ptRe.close(); return 1; } }), "PatriciaTrie re-entrant close in getter throws");
        if (!ptRe.closed) ptRe.close();
        const mmRe = new Multimap();
        throws(() => mmRe.put("k", { get x() { mmRe.close(); return 1; } }), "Multimap re-entrant close in getter throws");
        if (!mmRe.closed) mmRe.close();
        const tblRe = new Table();
        throws(() => tblRe.put("r", "c", { get x() { tblRe.close(); return 1; } }), "Table re-entrant close in getter throws");
        if (!tblRe.closed) tblRe.close();
    }

    // Valid structured values: Date, RegExp, BigInt, Uint8Array, nested object/array
    const structured = {
        u: undefined, n: null, b: true, f: 3.14, s: "hi\0!",
        bi: 123456789012345678901234567890n,
        u8: new Uint8Array([0, 128, 255]),
        dt: new Date(1700000000000),
        re: /abc\d+/gi,
        arr: [1, "two", { three: 3 }],
    };
    xa.set(1, structured);
    const got = xa.get(1);
    ok(got.bi === structured.bi && got.u8[2] === 255 && got.dt.getTime() === 1700000000000 &&
       got.re.source === structured.re.source && got.re.flags === structured.re.flags && got.s === "hi\0!",
       "Structured value roundtrip (Date/RegExp/BigInt/Uint8Array/NUL)");

    // Concurrent Promise.all reads + write-conflict error
    const rb = new RoaringBitmap();
    rb.addRange(0, 20000);
    const [s1, s2, s3, arr] = await Promise.all([
        rb.scan(0, 1000, { limit: 100 }),
        rb.scan(1000, 2000, { limit: 100 }),
        rb.hasMany([0, 5000, 19999]),
        rb.toArray(),
    ]);
    ok(s1.items.length === 100 && s2.items.length === 100 && s3[2] === 1 && arr.length === 20000,
        "Concurrent Promise.all reads succeed");

    // Concurrent sync + async writes serialize cleanly via io_rwlock (zero HTTP 500 busy storms), while close() still throws
    const bigBatch = new Uint32Array(50000);
    for (let i = 0; i < bigBatch.length; i++) bigBatch[i] = i + 100000;
    const pWrite = rb.addMany(bigBatch);
    throws(() => rb.close(), "close() while async write in flight still throws");
    const pWrite2 = rb.addMany([888888]);
    rb.add(999999);
    await Promise.all([pWrite, pWrite2]);
    ok(rb.has(149999) && rb.has(888888) && rb.has(999999), "Concurrent sync + async writes all completed cleanly");
    ok((await rb.verify()) === true, "verify() passes after concurrent writes");
    rb.close();

    // Symbol.dispose works
    {
        const tmp = new Multiset();
        tmp[Symbol.dispose]();
        ok(tmp.closed === true, "Symbol.dispose closes instance");
    }

    xa.close(); lru.close(); pt.close(); mm.close(); tbl.close();
});

await fs.removeAll(new fs.Path(baseDir));
cleanup();
__kitS.end();
print(`torture_2: ${passed} passed, ${failed} failed`);
if (failed > 0) {
    print("FAILURES:\n  - " + failures.join("\n  - "));
    throw new Error(`torture_2 failed: ${failed}`);
}

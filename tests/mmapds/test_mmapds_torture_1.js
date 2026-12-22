// covers: contract dyna:mmapds.BTree dyna:mmapds.BloomFilter dyna:mmapds.CountMinSketch dyna:mmapds.HyperLogLog dyna:mmapds.CuckooFilter dyna:mmapds.BitSet dyna:mmapds.Fenwick dyna:mmapds.SegTree dyna:mmapds.UnionFind dyna:mmapds.CSRGraph dyna:mmapds.KDTree dyna:mmapds.BKDTree dyna:mmapds.SuffixArray dyna:mmapds.RStarTree dyna:mmapds.RangeSet -- Adversarial Red-Team Torture Suite 1
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_mmapds_torture_1");
import * as fs from "dyna:file";
import * as rawMmapds from "dyna:mmapds";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";
const { mmapds, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "torture1");
const {
    BTree, BloomFilter, CountMinSketch, HyperLogLog, CuckooFilter,
    BitSet, Fenwick, SegTree, UnionFind, CSRGraph,
    KDTree, BKDTree, SuffixArray, RStarTree, RangeSet,
} = mmapds;

const tmpRoot = mdsTmpPath("dyna_mmapds_torture1");
await fs.makeDir(new fs.Path(tmpRoot), { recursive: true });
let seq = 0;
function mkPath(tag) {
    return new fs.Path(`${tmpRoot}/${tag}_${seq++}`);
}

let passed = 0;
let failed = 0;
const findings = [];

function check(cond, msg) {
    if (cond) {
        passed++;
    } else {
        failed++;
        findings.push(msg);
        print("  [FAIL] " + msg);
    }
}

function mustThrow(fn, msg, errName) {
    try {
        fn();
        failed++;
        const m = msg + " (expected throw, succeeded)";
        findings.push(m);
        print("  [FAIL] " + m);
    } catch (e) {
        if (errName && e && e.name !== errName) {
            failed++;
            const m = `${msg} (expected ${errName}, got ${e.name}: ${e.message})`;
            findings.push(m);
            print("  [FAIL] " + m);
        } else {
            passed++;
        }
    }
}

async function mustReject(fn, msg, errName) {
    try {
        await fn();
        failed++;
        const m = msg + " (expected reject/throw, resolved)";
        findings.push(m);
        print("  [FAIL] " + m);
    } catch (e) {
        if (errName && e && e.name !== errName) {
            failed++;
            const m = `${msg} (expected ${errName}, got ${e.name}: ${e.message})`;
            findings.push(m);
            print("  [FAIL] " + m);
        } else {
            passed++;
        }
    }
}

async function section(name, fn) {
    await __kitS.section(name, async () => {
        print(`\n=== SECTION: ${name} ===`);
        try {
            await fn();
        } catch (e) {
            failed++;
            const m = `SECTION ${name} uncaught exception: ${e && e.name}: ${e && e.message}\n${e && e.stack}`;
            findings.push(m);
            print("  [CRASH/EXC] " + m);
        }
    });
}

// ============================================================================
// 0. COMMON OPTIONS, NEW-CHECK, LIFECYCLE, READONLY & CLOSE
// ============================================================================
await section("0_common_ctor_options", async () => {
    // Calling constructors without `new` must throw TypeError
    const noNewCases = [
        ["BTree", () => BTree()],
        ["BloomFilter", () => BloomFilter({ bits: 1024 })],
        ["CountMinSketch", () => CountMinSketch({ width: 64 })],
        ["HyperLogLog", () => HyperLogLog({ precision: 10 })],
        ["CuckooFilter", () => CuckooFilter({ capacity: 64 })],
        ["BitSet", () => BitSet({ size: 64 })],
        ["Fenwick", () => Fenwick({ size: 8 })],
        ["SegTree", () => SegTree({ size: 8 })],
        ["UnionFind", () => UnionFind({ size: 8 })],
        ["CSRGraph", () => CSRGraph({ nodes: 3, edges: [] })],
        ["KDTree", () => KDTree({ points: [[0, 0]] })],
        ["BKDTree", () => BKDTree({ values: [1, 2, 3] })],
        ["SuffixArray", () => SuffixArray({ text: "abc" })],
        ["RStarTree", () => RStarTree({ dims: 2 })],
        ["RangeSet", () => RangeSet()],
    ];
    for (const [name, fn] of noNewCases) {
        mustThrow(fn, `${name}() without 'new' must throw TypeError`, "TypeError");
    }

    // Invalid partitionSize values (64 KiB .. 64 MiB valid power of two)
    const badPartSizes = [0, -1, -65536, 1, 8192, 16384, 32768, 65535, 65537, 98304, 134217728, 65536.5, NaN, Infinity, -Infinity, "65536", null, {}];
    for (const ps of badPartSizes) {
        mustThrow(() => new BTree({ partitionSize: ps }), `BTree bad partitionSize=${String(ps)}`);
    }

    // Invalid metaPartitionSize values (16 KiB .. 16 MiB valid power of two)
    const badMetaPartSizes = [0, -1, 8192, 16383, 16385, 24576, 33554432, 16384.5, NaN, Infinity, "16384", null];
    for (const mps of badMetaPartSizes) {
        mustThrow(() => new BTree({ metaPartitionSize: mps }), `BTree bad metaPartitionSize=${String(mps)}`);
    }

    // Invalid maxResidentBytes values
    const badResBytes = [0, -1, 16384, 65535, 65536.5, NaN, Infinity, -Infinity, 2 ** 53, "65536", null];
    for (const mb of badResBytes) {
        mustThrow(() => new BTree({ maxResidentBytes: mb }), `BTree bad maxResidentBytes=${String(mb)}`);
    }

    // Invalid path / readOnly without path / non-bool flags
    mustThrow(() => new BTree({ path: ".agent-work/tmp/not_a_path_obj" }), "BTree string path instead of Path");
    mustThrow(() => new BTree({ path: 123 }), "BTree numeric path");
    mustThrow(() => new BTree({ readOnly: true }), "BTree readOnly without path");
    mustThrow(() => new BTree({ readOnly: 1 }), "BTree non-bool readOnly");
    mustThrow(() => new BTree({ preload: "true" }), "BTree non-bool preload");
    mustThrow(() => new BTree([]), "BTree array as options");
    mustThrow(() => new BTree("opts"), "BTree string as options");

    // Hostile getter in options
    const hostileOpts = {
        get partitionSize() { throw new Error("boom_opt_getter"); }
    };
    mustThrow(() => new BTree(hostileOpts), "BTree hostile getter in options");

    // null / undefined options should work cleanly
    const bNull = new BTree(null);
    check(bNull.size === 0 && !bNull.closed, "BTree(null) succeeds");
    bNull.close();
    // Double close idempotence + dispose + Symbol.dispose
    bNull.close();
    bNull.dispose();
    bNull[Symbol.dispose]();
    check(bNull.closed === true, "BTree double-close/dispose idempotent");
});

// ============================================================================
// 1. BTree
// ============================================================================
await section("1_BTree", async () => {
    // Empty ops
    const bt = new BTree({ partitionSize: 65536 });
    check(bt.size === 0, "BTree empty size === 0");
    check(bt.get(0) === undefined, "BTree empty get");
    check(bt.has(0) === false, "BTree empty has");
    check(bt.delete(0) === false, "BTree empty delete");
    check(bt.first() === undefined, "BTree empty first");
    check(bt.last() === undefined, "BTree empty last");
    check(bt.rank(0) === 0, "BTree empty rank");
    check(bt.at(0) === undefined, "BTree empty at(0)");
    check(bt.at(-1) === undefined, "BTree empty at(-1)");
    const es = await bt.scan();
    check(es.items.length === 0 && es.done === true && es.nextCursor === undefined, "BTree empty scan");
    const egm = await bt.getMany([]);
    check(egm.length === 0, "BTree empty getMany([])");
    const egm2 = await bt.getMany([1, 2]);
    check(egm2.length === 2 && egm2[0] === undefined && egm2[1] === undefined, "BTree empty getMany([1,2])");

    // Weird keys
    mustThrow(() => bt.set(NaN, 1), "BTree.set(NaN) rejects");
    mustThrow(() => bt.get(NaN), "BTree.get(NaN) rejects");
    mustThrow(() => bt.has(NaN), "BTree.has(NaN) rejects");
    mustThrow(() => bt.delete(NaN), "BTree.delete(NaN) rejects");
    mustThrow(() => bt.rank(NaN), "BTree.rank(NaN) rejects");
    mustThrow(() => bt.set("1", 1), "BTree.set(string key) rejects");
    mustThrow(() => bt.set(1n, 1), "BTree.set(bigint key) rejects");
    mustThrow(() => bt.set(), "BTree.set() missing args rejects");

    // -0 vs +0 key normalization & ±Infinity & safe integer boundaries
    bt.set(-Infinity, "negInf");
    bt.set(Number.MIN_SAFE_INTEGER, "minSafe");
    bt.set(-0, "negZero");
    bt.set(+0, "posZero");
    bt.set(Number.MAX_SAFE_INTEGER, "maxSafe");
    bt.set(Infinity, "posInf");
    check(bt.get(-0) === "posZero" && bt.get(0) === "posZero", "BTree -0 and +0 map to same key");
    check(bt.size === 5, `BTree special keys size === 5, got ${bt.size}`);
    check(bt.first()[0] === -Infinity && bt.first()[1] === "negInf", "BTree first is -Infinity");
    check(bt.last()[0] === Infinity && bt.last()[1] === "posInf", "BTree last is +Infinity");

    // BTree.at weird index args (NaN, float, string, Infinity)
    check(bt.at(NaN) === undefined, `BTree.at(NaN) should be undefined or throw, got ${JSON.stringify(bt.at(NaN))}`);
    check(bt.at(1.5) === undefined, `BTree.at(1.5) should be undefined or throw, got ${JSON.stringify(bt.at(1.5))}`);
    check(bt.at(Infinity) === undefined, `BTree.at(Infinity) should be undefined or throw, got ${JSON.stringify(bt.at(Infinity))}`);
    check(bt.at("0") === undefined, `BTree.at("0") should be undefined or throw, got ${JSON.stringify(bt.at("0"))}`);

    // Weird values
    bt.clear();
    bt.set(1, undefined);
    check(bt.has(1) === true && bt.get(1) === undefined, "BTree stores undefined distinct from absent");
    bt.set(2, null);
    bt.set(3, true);
    bt.set(4, false);
    bt.set(5, -0);
    check(Object.is(bt.get(5), -0), "BTree preserves -0 value");
    bt.set(6, NaN);
    check(Number.isNaN(bt.get(6)), "BTree preserves NaN value");
    bt.set(7, Infinity);
    bt.set(8, -Infinity);
    check(bt.get(7) === Infinity && bt.get(8) === -Infinity, "BTree preserves ±Infinity values");
    bt.set(9, 0n);
    bt.set(10, -1n);
    bt.set(11, (1n << 63n) - 1n);
    bt.set(12, (1n << 64n) - 1n);
    bt.set(13, 1n << 64n);
    bt.set(14, -(1n << 63n) - 1n);
    bt.set(15, 1n << 200n);
    check(bt.get(9) === 0n && bt.get(10) === -1n && bt.get(11) === ((1n << 63n) - 1n)
        && bt.get(12) === ((1n << 64n) - 1n) && bt.get(13) === (1n << 64n)
        && bt.get(14) === (-(1n << 63n) - 1n) && bt.get(15) === (1n << 200n), "BTree preserves arbitrary BigInts");

    // Strings: empty, embedded NUL, emoji, multi-byte UTF-8, lone surrogate, huge 120KB string
    bt.set(20, "");
    bt.set(21, "a\0b\0c");
    bt.set(22, "🚀🔥こんにちは世界𐐷");
    const loneSurr = "\uD800";
    bt.set(23, loneSurr);
    const hugeStr = "Z".repeat(120000);
    bt.set(24, hugeStr);
    check(bt.get(20) === "", "BTree empty string");
    check(bt.get(21) === "a\0b\0c" && bt.get(21).length === 5, "BTree embedded NUL string");
    check(bt.get(22) === "🚀🔥こんにちは世界𐐷", "BTree emoji/UTF-8 string");
    const gotSurr = bt.get(23);
    check(typeof gotSurr === "string" && gotSurr.length >= 1, `BTree lone surrogate roundtrip (len=${gotSurr.length})`);
    check(bt.get(24) === hugeStr, "BTree 120KB multi-chunk blob string");

    // Uint8Array: empty, sub-array view with non-zero byteOffset, 120KB Uint8Array, SharedArrayBuffer reject
    const emptyU8 = new Uint8Array(0);
    bt.set(30, emptyU8);
    const gotEmptyU8 = bt.get(30);
    check(gotEmptyU8 instanceof Uint8Array && gotEmptyU8.length === 0, "BTree empty Uint8Array(0)");

    const backing = new Uint8Array([10, 20, 30, 40, 50, 60]);
    const subView = new Uint8Array(backing.buffer, 2, 3); // [30, 40, 50]
    bt.set(31, subView);
    const gotSub = bt.get(31);
    check(gotSub instanceof Uint8Array && gotSub.length === 3 && gotSub[0] === 30 && gotSub[2] === 50, "BTree Uint8Array subarray with byteOffset");

    const hugeU8 = new Uint8Array(120000);
    for (let i = 0; i < hugeU8.length; i++) hugeU8[i] = i & 255;
    bt.set(32, hugeU8);
    const gotHugeU8 = bt.get(32);
    check(gotHugeU8 instanceof Uint8Array && gotHugeU8.length === 120000 && gotHugeU8[119999] === (119999 & 255), "BTree 120KB Uint8Array");

    if (typeof SharedArrayBuffer !== "undefined") {
        const sabView = new Uint8Array(new SharedArrayBuffer(16));
        mustThrow(() => bt.set(33, sabView), "BTree rejects SharedArrayBuffer view", "TypeError");
        mustThrow(() => bt.set(33, { buf: sabView }), "BTree rejects nested SharedArrayBuffer view", "TypeError");
    }
    mustThrow(() => bt.set(34, new Float64Array([1, 2])), "BTree rejects Float64Array value", "TypeError");

    // Date(NaN), valid Date, RegExp with flags, null-proto plain object
    bt.set(40, new Date(NaN));
    check(bt.get(40) instanceof Date && Number.isNaN(bt.get(40).getTime()), "BTree preserves Date(NaN)");
    bt.set(41, new Date(1700000000000));
    check(bt.get(41) instanceof Date && bt.get(41).getTime() === 1700000000000, "BTree preserves Date");
    bt.set(42, /foo\d+bar/gim);
    const gotRe = bt.get(42);
    check(gotRe instanceof RegExp && gotRe.source === "foo\\d+bar" && gotRe.flags === "gim", "BTree preserves RegExp with flags");
    const nullProto = Object.create(null);
    nullProto.a = 1;
    bt.set(43, nullProto);
    check(bt.get(43).a === 1, "BTree preserves Object.create(null)");

    // Deeply nested objects (depth > 64) & cyclic objects/arrays & unsupported types
    let deep = { v: 1 };
    for (let i = 0; i < 70; i++) deep = { next: deep };
    mustThrow(() => bt.set(50, deep), "BTree rejects object depth > 64", "TypeError");

    const cycObj = {};
    cycObj.self = cycObj;
    mustThrow(() => bt.set(51, cycObj), "BTree rejects cyclic object", "TypeError");

    const cycArr = [];
    cycArr.push(cycArr);
    mustThrow(() => bt.set(52, cycArr), "BTree rejects cyclic array", "TypeError");

    // Non-cyclic diamond (shared reference) should SUCCEED!
    const shared = { x: 42 };
    bt.set(53, { a: shared, b: shared });
    const gotDiamond = bt.get(53);
    check(gotDiamond.a.x === 42 && gotDiamond.b.x === 42, "BTree allows non-cyclic shared reference (diamond)");

    mustThrow(() => bt.set(54, () => {}), "BTree rejects function", "TypeError");
    mustThrow(() => bt.set(55, Symbol("s")), "BTree rejects Symbol", "TypeError");
    class CustomClass { constructor() { this.a = 1; } }
    mustThrow(() => bt.set(56, new CustomClass()), "BTree rejects class instance", "TypeError");
    mustThrow(() => bt.set(57, new Map()), "BTree rejects Map", "TypeError");
    mustThrow(() => bt.set(58, new Set()), "BTree rejects Set", "TypeError");

    // Hostile getter that throws
    mustThrow(() => bt.set(60, { get x() { throw new Error("getter_boom"); } }), "BTree hostile throwing getter");

    // Hostile getter that calls bt.close() re-entrantly
    mustThrow(() => bt.set(61, { get x() { bt.close(); return 1; } }), "BTree re-entrant close in getter throws");
    check(!bt.closed, "BTree still open after blocked re-entrant close");

    // Hostile getter that mutates bt heavily (growing meta.mds!) while active_blob_part pointer is held!
    let reMutErr = null;
    try {
        bt.set(62, {
            get x() {
                const pad = "Q".repeat(2000);
                for (let i = 1000; i < 1900; i++) bt.set(i, pad + i);
                return "survived_reentrant_meta_growth";
            }
        });
    } catch (e) {
        reMutErr = e;
    }
    check(reMutErr !== null || (bt.get(62) && bt.get(62).x === "survived_reentrant_meta_growth"),
        `BTree re-entrant mutation+meta-growth during set: ${reMutErr ? "threw " + reMutErr.message : "succeeded cleanly"}`);

    // Proxy value
    const px = new Proxy({ a: 1 }, {});
    try {
        bt.set(63, px);
        check(bt.get(63).a === 1, "BTree Proxy over plain object roundtrips");
    } catch (e) {
        check(e instanceof TypeError, "BTree Proxy throws TypeError cleanly");
    }

    // Scan edge cases
    await mustReject(() => bt.scan(NaN, 10), "BTree.scan(NaN)");
    await mustReject(() => bt.scan(0, 10, { limit: 0 }), "BTree.scan limit=0");
    await mustReject(() => bt.scan(0, 10, { limit: -1 }), "BTree.scan limit=-1");
    await mustReject(() => bt.scan(0, 10, { limit: 1048577 }), "BTree.scan limit > max");
    await mustReject(() => bt.scan(0, 10, { limit: NaN }), "BTree.scan limit=NaN");
    await mustReject(() => bt.scan(0, 10, { limit: 1.5 }), "BTree.scan float limit=1.5");
    const invScan = await bt.scan(100, 10);
    check(invScan.items.length === 0 && invScan.done === true, "BTree.scan(lo > hi) returns empty");
    bt.close();

    // Churn -> delete all -> reinsert -> compact -> persist -> reopen readOnly -> verify
    const pDir = mkPath("btree_churn");
    const b2 = new BTree({ path: pDir, partitionSize: 65536 });
    for (let i = 0; i < 2000; i++) b2.set(i, { i, s: "v".repeat(40) + i });
    for (let i = 0; i < 2000; i++) check(b2.delete(i) === true, `BTree churn delete ${i}`);
    check(b2.size === 0 && b2.first() === undefined && b2.last() === undefined, "BTree empty after deleting all 2000");
    await b2.compact();
    for (let i = 0; i < 500; i++) b2.set(i * 2, "re_" + i);
    check(b2.size === 500 && b2.get(998) === "re_499", "BTree reinsert after full wipe + compact");
    await b2.persist({ full: true });
    check(await b2.verify() === true, "BTree verify after full persist");
    b2.close();

    let bClosed = bt;
    if (isDisk) {
        // ReadOnly checks on every mutating method
        const bRo = BTree.open({ path: pDir, readOnly: true });
        check(bRo.size === 500 && bRo.get(0) === "re_0" && bRo.get(998) === "re_499", "BTree readOnly reopened intact");
        mustThrow(() => bRo.set(1, "x"), "BTree readOnly set rejects", "TypeError");
        mustThrow(() => bRo.delete(0), "BTree readOnly delete rejects", "TypeError");
        mustThrow(() => bRo.clear(), "BTree readOnly clear rejects", "TypeError");
        await mustReject(() => bRo.compact(), "BTree readOnly compact rejects");
        await mustReject(() => bRo.persist(), "BTree readOnly persist rejects");
        check(await bRo.verify() === true, "BTree readOnly verify still true after rejected mutations");
        bRo.close();
        bClosed = bRo;
    }

    // 1 MiB partitionSize split + persist + reopen
    const p1m = mkPath("btree_1mb");
    const bt1m = new BTree({ path: p1m, partitionSize: 1048576 });
    for (let i = 0; i < 4000; i++) bt1m.set(i * 5, "v_" + i);
    await bt1m.persist();
    check(await bt1m.verify() === true && bt1m.size === 4000, "BTree 1MiB disk split verify");
    bt1m.close();
    if (isDisk) {
        const bt1mRo = BTree.open({ path: p1m, readOnly: true });
        check(bt1mRo.size === 4000 && bt1mRo.get(19995) === "v_3999", "BTree 1MiB reopen readOnly");
        bt1mRo.close();
    }

    // Use-after-close on every method & getter
    check(bClosed.closed === true, "BTree closed getter true");
    mustThrow(() => bClosed.size, "BTree closed .size");
    mustThrow(() => bClosed.get(0), "BTree closed .get");
    mustThrow(() => bClosed.has(0), "BTree closed .has");
    mustThrow(() => bClosed.set(0, 1), "BTree closed .set");
    mustThrow(() => bClosed.delete(0), "BTree closed .delete");
    mustThrow(() => bClosed.clear(), "BTree closed .clear");
    mustThrow(() => bClosed.first(), "BTree closed .first");
    mustThrow(() => bClosed.last(), "BTree closed .last");
    mustThrow(() => bClosed.rank(0), "BTree closed .rank");
    mustThrow(() => bClosed.at(0), "BTree closed .at");
    mustThrow(() => bClosed.mmapStats(), "BTree closed .mmapStats");
    await mustReject(() => bClosed.scan(), "BTree closed .scan");
    await mustReject(() => bClosed.getMany([0]), "BTree closed .getMany");
    await mustReject(() => bClosed.persist(), "BTree closed .persist");
    await mustReject(() => bClosed.verify(), "BTree closed .verify");
    await mustReject(() => bClosed.evictCold(), "BTree closed .evictCold");
    await mustReject(() => bClosed.compact(), "BTree closed .compact");
});

// ============================================================================
// 2. BloomFilter
// ============================================================================
await section("2_BloomFilter", async () => {
    mustThrow(() => new BloomFilter(), "BloomFilter missing bits");
    mustThrow(() => new BloomFilter(1024), "BloomFilter positional bits rejected");
    mustThrow(() => new BloomFilter({ bits: 0 }), "BloomFilter bits=0");
    mustThrow(() => new BloomFilter({ bits: -10 }), "BloomFilter bits=-10");
    mustThrow(() => new BloomFilter({ bits: NaN }), "BloomFilter bits=NaN");
    mustThrow(() => new BloomFilter({ bits: Infinity }), "BloomFilter bits=Infinity");
    mustThrow(() => new BloomFilter({ bits: 2 ** 31 }), "BloomFilter bits > 2^30");
    mustThrow(() => new BloomFilter({ bits: 100.5 }), "BloomFilter float bits=100.5");
    mustThrow(() => new BloomFilter({ bits: 1024, hashes: NaN }), "BloomFilter hashes=NaN");
    mustThrow(() => new BloomFilter({ bits: 1024, hashes: Infinity }), "BloomFilter hashes=Infinity");
    mustThrow(() => new BloomFilter({ bits: 1024, hashes: -1 }), "BloomFilter hashes=-1");
    mustThrow(() => new BloomFilter({ bits: 1024, hashes: 33 }), "BloomFilter hashes=33");
    mustThrow(() => new BloomFilter({ bits: 1024, hashes: "3" }), "BloomFilter string hashes");
    mustThrow(() => new BloomFilter({ bits: 1024, hashes: 3, seed: -1 }), "BloomFilter seed=-1");
    mustThrow(() => new BloomFilter({ bits: 1024, hashes: 3, seed: -1n }), "BloomFilter seed=-1n");
    mustThrow(() => new BloomFilter({ bits: 1024, hashes: 3, seed: 1n << 64n }), "BloomFilter seed=2^64");
    mustThrow(() => new BloomFilter({ bits: 1024, hashes: 3, seed: 1.5 }), "BloomFilter seed=1.5");
    mustThrow(() => new BloomFilter({ bits: 1024, hashes: 3, seed: "42" }), "BloomFilter seed='42'");

    const bf = new BloomFilter({ bits: 1 << 20, hashes: 5, seed: 123n, partitionSize: 65536 });
    check(bf.setBits === 0 && bf.mayContain("") === false, "BloomFilter empty");
    bf.add("");
    bf.add("a\0b");
    bf.add("🚀");
    bf.add("X".repeat(100000));
    check(bf.mayContain("") && bf.mayContain("a\0b") && bf.mayContain("🚀") && bf.mayContain("X".repeat(100000)),
        "BloomFilter weird keys");
    check(!bf.mayContain("a\0c"), "BloomFilter distinguishes after NUL");

    // Hostile toString calling close() inside add()
    mustThrow(() => bf.add({ toString() { bf.close(); return "x"; } }), "BloomFilter re-entrant close in add() toString");
    check(!bf.closed, "BloomFilter still open after blocked re-entrant close");
    await mustReject(() => bf.addMany([Symbol("s")]), "BloomFilter addMany([Symbol]) rejects");
    await mustReject(() => bf.addMany("not_an_array"), "BloomFilter addMany(string) rejects");
    await bf.addMany([]);
    const emptyRes = await bf.mayContainMany([]);
    check(emptyRes instanceof Uint8Array && emptyRes.length === 0, "BloomFilter mayContainMany([])");

    // Self-merge
    const sbBefore = bf.setBits;
    await bf.merge(bf);
    check(bf.setBits === sbBefore, "BloomFilter self-merge preserves setBits");

    // Cross-partitionSize merge (65536 vs 131072)
    const bf128 = new BloomFilter({ bits: 1 << 20, hashes: 5, seed: 123n, partitionSize: 131072 });
    bf128.add("from_128k_part");
    await bf.merge(bf128);
    check(bf.mayContain("from_128k_part"), "BloomFilter cross-partitionSize merge 128K -> 64K works");
    bf128.close();

    // Mismatched merge (different bits / hashes / seed)
    const bfDiffSeed = new BloomFilter({ bits: 1 << 20, hashes: 5, seed: 999n, partitionSize: 65536 });
    await mustReject(() => bf.merge(bfDiffSeed), "BloomFilter merge mismatched seed rejects");
    bfDiffSeed.close();
    const bfDiffBits = new BloomFilter({ bits: 1 << 19, hashes: 5, seed: 123n, partitionSize: 65536 });
    await mustReject(() => bf.merge(bfDiffBits), "BloomFilter merge mismatched bits rejects");
    bfDiffBits.close();

    // Persist + readOnly + closed
    const pDir = mkPath("bloom_ro");
    const bfDisk = new BloomFilter({ bits: 1 << 20, hashes: 4, seed: 7n, path: pDir, partitionSize: 65536 });
    bfDisk.add("hello");
    await bfDisk.persist();
    bfDisk.close();

    let bfClosed = bfDisk;
    if (isDisk) {
        const bfRo = BloomFilter.open({ path: pDir, readOnly: true });
        check(bfRo.mayContain("hello") === true, "BloomFilter readOnly lookup");
        mustThrow(() => bfRo.add("nope"), "BloomFilter readOnly add");
        mustThrow(() => bfRo.clear(), "BloomFilter readOnly clear");
        await mustReject(() => bfRo.addMany(["nope"]), "BloomFilter readOnly addMany");
        await mustReject(() => bfRo.merge(bf), "BloomFilter readOnly merge");
        await mustReject(() => bfRo.persist(), "BloomFilter readOnly persist");
        bfRo.close();
        bfClosed = bfRo;
    }

    mustThrow(() => bfClosed.bits, "BloomFilter closed .bits");
    mustThrow(() => bfClosed.add("a"), "BloomFilter closed .add");
    mustThrow(() => bfClosed.mayContain("a"), "BloomFilter closed .mayContain");
    await mustReject(() => bfClosed.merge(bf), "BloomFilter closed .merge");
    await mustReject(() => bf.merge(bfClosed), "BloomFilter merge with closed other");
    bf.close();
});

// ============================================================================
// 3. CountMinSketch
// ============================================================================
await section("3_CountMinSketch", async () => {
    mustThrow(() => new CountMinSketch(), "CMS missing width");
    mustThrow(() => new CountMinSketch(64), "CMS positional width rejected");
    mustThrow(() => new CountMinSketch({ width: 0 }), "CMS width=0");
    mustThrow(() => new CountMinSketch({ width: -5 }), "CMS width=-5");
    mustThrow(() => new CountMinSketch({ width: NaN }), "CMS width=NaN");
    mustThrow(() => new CountMinSketch({ width: 100.5 }), "CMS float width");
    mustThrow(() => new CountMinSketch({ width: 100, depth: 0 }), "CMS depth=0");
    mustThrow(() => new CountMinSketch({ width: 100, depth: 65 }), "CMS depth=65");
    mustThrow(() => new CountMinSketch({ width: 100, depth: 3.5 }), "CMS float depth");
    mustThrow(() => new CountMinSketch({ width: 1 << 22, depth: 5 }), "CMS width*depth > 2^24");

    const cms = new CountMinSketch({ width: 4096, depth: 4, seed: 55n, partitionSize: 65536 });
    check(cms.totalCount === 0 && cms.count("x") === 0, "CMS empty");
    mustThrow(() => cms.add("x", -1), "CMS add negative n");
    mustThrow(() => cms.add("x", NaN), "CMS add NaN n");
    mustThrow(() => cms.add("x", Infinity), "CMS add Infinity n");
    mustThrow(() => cms.add("x", "5"), "CMS add string n");
    // NOTE: testing float n and huge n (1e30 -> UBSan float-cast-overflow in mmapds-sketch.c:522 & :561)
    const cmsUb = new CountMinSketch({ width: 64, depth: 2 });
    mustThrow(() => cmsUb.add("x", 1.5), "CMS add float n=1.5");
    mustThrow(() => cmsUb.add("x", 1e30), "CMS add huge n=1e30 (UBSan float-cast-overflow)");
    await mustReject(() => cmsUb.addMany(["x"], [1e30]), "CMS addMany huge count=1e30 (UBSan float-cast-overflow)");
    cmsUb.close();

    cms.add("x", 0);
    check(cms.totalCount === 0, `CMS add 0 leaves totalCount 0, got ${cms.totalCount}`);
    cms.add("", 3);
    cms.add("a\0b", 7);
    check(cms.count("") >= 3 && cms.count("a\0b") >= 7, "CMS empty & NUL keys");

    // Empty Float64Array(0) & subarray view & SharedArrayBuffer
    await cms.addMany([], new Float64Array(0));
    const fb = new Float64Array([99, 10, 20, 88]);
    const fsub = new Float64Array(fb.buffer, 8, 2); // [10, 20]
    await cms.addMany(["k1", "k2"], fsub);
    check(cms.count("k1") >= 10 && cms.count("k2") >= 20, "CMS addMany Float64Array subarray");
    if (typeof SharedArrayBuffer !== "undefined") {
        const sabF64 = new Float64Array(new SharedArrayBuffer(16));
        await mustReject(() => cms.addMany(["a", "b"], sabF64), "CMS addMany rejects SharedArrayBuffer");
    }
    await mustReject(() => cms.addMany(["a"], [1, 2]), "CMS addMany length mismatch");
    await mustReject(() => cms.addMany(["a"], [-1]), "CMS addMany negative count");

    // Self-merge & cross-partitionSize merge
    const beforeTotal = cms.totalCount;
    await cms.merge(cms);
    check(cms.totalCount === beforeTotal * 2, "CMS self-merge doubles totalCount");

    const cms128 = new CountMinSketch({ width: 4096, depth: 4, seed: 55n, partitionSize: 131072 });
    cms128.add("cross", 13);
    await cms.merge(cms128);
    check(cms.count("cross") >= 13, "CMS cross-partitionSize merge 128K -> 64K");
    cms128.close();

    // Persist + readOnly + closed
    const pDir = mkPath("cms_ro");
    const cDisk = new CountMinSketch({ width: 512, depth: 4, seed: 11n, path: pDir, partitionSize: 65536 });
    cDisk.add("tok", 9);
    await cDisk.persist();
    cDisk.close();
    let cClosed = cDisk;
    if (isDisk) {
        const cRo = CountMinSketch.open({ path: pDir, readOnly: true });
        check(cRo.count("tok") >= 9, "CMS readOnly count");
        mustThrow(() => cRo.add("tok", 1), "CMS readOnly add");
        mustThrow(() => cRo.clear(), "CMS readOnly clear");
        await mustReject(() => cRo.addMany(["a"]), "CMS readOnly addMany");
        await mustReject(() => cRo.merge(cms), "CMS readOnly merge");
        cRo.close();
        cClosed = cRo;
    }
    mustThrow(() => cClosed.width, "CMS closed .width");
    mustThrow(() => cClosed.count("tok"), "CMS closed .count");
    cms.close();
});

// ============================================================================
// 4. HyperLogLog
// ============================================================================
await section("4_HyperLogLog", async () => {
    mustThrow(() => new HyperLogLog(10), "HLL positional precision rejected");
    mustThrow(() => new HyperLogLog({ precision: 3 }), "HLL precision=3");
    mustThrow(() => new HyperLogLog({ precision: 19 }), "HLL precision=19");
    mustThrow(() => new HyperLogLog({ precision: 10.5 }), "HLL float precision");
    mustThrow(() => new HyperLogLog({ precision: NaN }), "HLL NaN precision");
    mustThrow(() => new HyperLogLog({ precision: "12" }), "HLL string precision");

    const hll4 = new HyperLogLog({ precision: 4, seed: 1n });
    check(hll4.precision === 4 && hll4.registers === 16 && hll4.count() === 0, "HLL p=4 empty");
    hll4.add("one");
    check(hll4.count() > 0 && hll4.count() < 3, `HLL p=4 single item count=${hll4.count()}`);
    hll4.clear();
    check(hll4.count() === 0, "HLL p=4 clear resets count to 0");
    hll4.close();

    // p=18 crosses multiple 64KB partitions (262144 bytes = 4 partitions!)
    const pDir = mkPath("hll_p18");
    const h1 = new HyperLogLog({ precision: 18, seed: 77n, path: pDir, partitionSize: 65536 });
    const h2 = new HyperLogLog({ precision: 18, seed: 77n, partitionSize: 131072 });
    const ks1 = [], ks2 = [];
    for (let i = 0; i < 3000; i++) { ks1.push("a" + i); ks2.push("b" + i); }
    await h1.addMany(ks1);
    await h2.addMany(ks2);
    await h1.merge(h1); // self-merge
    await h1.merge(h2); // cross-partitionSize merge
    const est = h1.count();
    check(Math.abs(est - 6000) / 6000 < 0.05, `HLL p=18 cross-part merge est=${est}`);

    const hDiff = new HyperLogLog({ precision: 14, seed: 77n });
    await mustReject(() => h1.merge(hDiff), "HLL merge mismatched precision");
    hDiff.close();
    const hDiffSeed = new HyperLogLog({ precision: 18, seed: 88n });
    await mustReject(() => h1.merge(hDiffSeed), "HLL merge mismatched seed");
    hDiffSeed.close();

    await h1.persist();
    check(await h1.verify() === true, "HLL p=18 verify");
    h1.close();
    h2.close();

    // CRITICAL PROBE: HLL persist() -> count() -> verify() -> close() -> open()
    const pHllCorrupt = mkPath("hll_count_corrupts_meta");
    const hCor = new HyperLogLog({ precision: 10, seed: 42n, path: pHllCorrupt, partitionSize: 65536 });
    hCor.add("item_1");
    hCor.add("item_2");
    await hCor.persist({ full: true });
    check(await hCor.verify() === true, "HLL verify BEFORE count() is true");
    const cAfterPersist = hCor.count();
    check(cAfterPersist > 0, `HLL count() after persist = ${cAfterPersist}`);
    const vAfterCount = await hCor.verify();
    check(vAfterCount === true, `HLL verify() AFTER count() must still be true (got ${vAfterCount})`);
    hCor.close();
    if (isDisk) {
        let hReopened = null;
        try {
            hReopened = HyperLogLog.open({ path: pHllCorrupt, readOnly: true });
        } catch (e) {
            check(false, `HLL.open() after persist()+count()+close() threw: ${e.name}: ${e.message}`);
        }
        if (hReopened) {
            check(hReopened.count() === cAfterPersist, "HLL reopened count matches after persist()+count()");
            hReopened.close();
        }
    }

    let hClosed = hCor;
    if (isDisk) {
        const hRo = HyperLogLog.open({ path: pDir, readOnly: true });
        check(hRo.count() === est, "HLL readOnly reopened count matches");
        mustThrow(() => hRo.add("x"), "HLL readOnly add");
        mustThrow(() => hRo.clear(), "HLL readOnly clear");
        await mustReject(() => hRo.addMany(["x"]), "HLL readOnly addMany");
        hRo.close();
        hClosed = hRo;
    }
    mustThrow(() => hClosed.count(), "HLL closed count");
    mustThrow(() => hClosed.precision, "HLL closed precision");
});

// ============================================================================
// 5. CuckooFilter
// ============================================================================
await section("5_CuckooFilter", async () => {
    mustThrow(() => new CuckooFilter(), "Cuckoo missing capacity");
    mustThrow(() => new CuckooFilter(64), "Cuckoo positional capacity rejected");
    mustThrow(() => new CuckooFilter({ capacity: 0 }), "Cuckoo capacity=0");
    mustThrow(() => new CuckooFilter({ capacity: -1 }), "Cuckoo capacity=-1");
    mustThrow(() => new CuckooFilter({ capacity: NaN }), "Cuckoo capacity=NaN");
    mustThrow(() => new CuckooFilter({ capacity: 10.5 }), "Cuckoo float capacity");
    mustThrow(() => new CuckooFilter({ capacity: 2 ** 27 }), "Cuckoo capacity > 2^26");

    const cf = new CuckooFilter({ capacity: 64, seed: 9n, partitionSize: 65536 });
    check(cf.size === 0 && cf.loadFactor === 0 && cf.mayContain("x") === false && cf.delete("x") === false, "Cuckoo empty");
    // Fill until full
    let added = 0;
    const inserted = [];
    for (let i = 0; i < 500; i++) {
        const k = "ck_" + i;
        if (cf.add(k)) { added++; inserted.push(k); }
        else break;
    }
    check(added > 0 && added < 500 && cf.size === added, `Cuckoo filled cleanly: added=${added}, cap=${cf.capacity}`);
    check(cf.loadFactor > 0 && cf.loadFactor <= 1.0, `Cuckoo loadFactor=${cf.loadFactor} (size=${cf.size}, cap=${cf.capacity})`);
    // Persist & reopen a full/stashed CuckooFilter to verify stash survives disk roundtrip
    const pStash = mkPath("cuckoo_stash");
    const cfSt = new CuckooFilter({ capacity: 32, seed: 9n, path: pStash, partitionSize: 65536 });
    const stKeys = [];
    for (let i = 0; i < 300; i++) {
        const k = "st_" + i;
        if (cfSt.add(k)) stKeys.push(k);
        else break;
    }
    await cfSt.persist();
    check(await cfSt.verify() === true, "Cuckoo stashed verify");
    cfSt.close();
    if (isDisk) {
        const cfStRe = CuckooFilter.open({ path: pStash });
        let allFound = true;
        for (const k of stKeys) { if (!cfStRe.mayContain(k)) { allFound = false; break; } }
        check(allFound && cfStRe.size === stKeys.length, `Cuckoo stashed keys survive persist/reopen (n=${stKeys.length})`);
        cfStRe.close();
    }
    // addMany on full filter returns 0 cleanly without error
    const addMore = await cf.addMany(["extra1", "extra2"]);
    check(addMore >= 0 && addMore <= 2, `Cuckoo addMany on near-full returned ${addMore}`);
    // Delete all inserted keys -> size returns to 0
    for (const k of inserted) check(cf.delete(k) === true, `Cuckoo delete ${k}`);
    check(cf.delete(inserted[0]) === false || cf.size >= 0, "Cuckoo double delete safe");
    cf.clear();
    check(cf.size === 0, "Cuckoo clear resets size");

    // Batch addMany / mayContainMany / deleteMany + persist + readOnly
    const pDir = mkPath("cuckoo_ro");
    const c2 = new CuckooFilter({ capacity: 1024, seed: 3n, path: pDir, partitionSize: 65536 });
    const keys = [];
    for (let i = 0; i < 300; i++) keys.push("k\0_" + i);
    const nAdd = await c2.addMany(keys);
    check(nAdd === 300, `Cuckoo addMany 300 got ${nAdd}`);
    const hits = await c2.mayContainMany(keys);
    check(hits.length === 300 && hits.every(v => v === 1), "Cuckoo zero false negatives");
    const nDel = await c2.deleteMany(keys.slice(0, 100));
    check(nDel === 100 && c2.size === 200, `Cuckoo deleteMany 100 got ${nDel}, size=${c2.size}`);
    await c2.persist();
    check(await c2.verify() === true, "Cuckoo verify");
    c2.close();

    let cClosed = c2;
    if (isDisk) {
        const cRo = CuckooFilter.open({ path: pDir, readOnly: true });
        check(cRo.size === 200 && cRo.mayContain(keys[250]) === true, "Cuckoo readOnly intact");
        mustThrow(() => cRo.add("x"), "Cuckoo readOnly add");
        mustThrow(() => cRo.delete(keys[250]), "Cuckoo readOnly delete");
        mustThrow(() => cRo.clear(), "Cuckoo readOnly clear");
        await mustReject(() => cRo.addMany(["x"]), "Cuckoo readOnly addMany");
        await mustReject(() => cRo.deleteMany(["x"]), "Cuckoo readOnly deleteMany");
        cRo.close();
        cClosed = cRo;
    }
    mustThrow(() => cClosed.size, "Cuckoo closed .size");
    mustThrow(() => cClosed.mayContain("x"), "Cuckoo closed .mayContain");
    cf.close();
});

// ============================================================================
// 6. BitSet
// ============================================================================
await section("6_BitSet", async () => {
    mustThrow(() => new BitSet(64), "BitSet positional size rejected");
    mustThrow(() => new BitSet({ size: -1 }), "BitSet negative nbits");
    mustThrow(() => new BitSet({ size: NaN }), "BitSet NaN nbits");
    mustThrow(() => new BitSet({ size: 10.5 }), "BitSet float nbits");
    mustThrow(() => new BitSet({ size: 2 ** 31 }), "BitSet nbits > 2^30");

    const bs = new BitSet({ size: 0, partitionSize: 65536 });
    check(bs.count === 0 && bs.size === 0 && bs.get(0) === false && bs.nextSet(0) === -1 && bs.toArray().length === 0, "BitSet empty");
    mustThrow(() => bs.set(-1), "BitSet set(-1)");
    mustThrow(() => bs.set(NaN), "BitSet set(NaN)");
    mustThrow(() => bs.set(1.5), "BitSet set(1.5)");
    mustThrow(() => bs.set(2 ** 30), "BitSet set(2^30)");
    mustThrow(() => bs.get(-1), "BitSet get(-1)");
    mustThrow(() => bs.clear(-1), "BitSet clear(-1)");
    mustThrow(() => bs.flip(-1), "BitSet flip(-1)");

    // Boundaries across 64KB partition (65536 * 8 = 524288 bits per partition)
    const boundaries = [0, 1, 63, 64, 524287, 524288, 1048576, 1200000];
    for (const b of boundaries) bs.set(b);
    check(bs.count === boundaries.length, `BitSet boundary count=${bs.count}`);
    check(bs.nextSet(524288) === 524288 && bs.nextSet(524289) === 1048576 && bs.nextSet(1200001) === -1, "BitSet nextSet across partitions");
    bs.flip(64);
    check(bs.get(64) === false && bs.count === boundaries.length - 1, "BitSet flip off");
    bs.flip(64);
    check(bs.get(64) === true && bs.count === boundaries.length, "BitSet flip on");

    // Empty TypedArrays & subarray view & SharedArrayBuffer
    await bs.setMany(new Uint32Array(0));
    await bs.clearMany(new Int32Array(0));
    const gm0 = await bs.getMany(new Uint32Array(0));
    check(gm0 instanceof Uint8Array && gm0.length === 0, "BitSet empty Uint32Array(0) works");

    const u32Buf = new Uint32Array([999, 5, 10, 888]);
    const u32Sub = new Uint32Array(u32Buf.buffer, 4, 2); // [5, 10]
    await bs.setMany(u32Sub);
    check(bs.get(5) && bs.get(10), "BitSet setMany Uint32Array subarray with byteOffset");

    if (typeof SharedArrayBuffer !== "undefined") {
        const sabU32 = new Uint32Array(new SharedArrayBuffer(16));
        await mustReject(() => bs.setMany(sabU32), "BitSet setMany rejects SharedArrayBuffer");
    }

    // Self bitops: and(bs), or(bs), xor(bs)
    const beforeArr = bs.toArray();
    await bs.and(bs);
    check(bs.count === beforeArr.length, `BitSet self-and preserves count=${bs.count}`);
    await bs.or(bs);
    check(bs.count === beforeArr.length, `BitSet self-or preserves count=${bs.count}`);
    await bs.xor(bs);
    check(bs.count === 0 && bs.toArray().length === 0, `BitSet self-xor clears all bits, got count=${bs.count}`);

    // Cross-partitionSize bitops (65536 vs 131072)
    const bs64 = new BitSet({ size: 0, partitionSize: 65536 });
    const bs128 = new BitSet({ size: 0, partitionSize: 131072 });
    bs64.set(1).set(600000).set(1200000);
    bs128.set(600000).set(1500000);
    await bs64.or(bs128);
    check(bs64.get(1) && bs64.get(600000) && bs64.get(1200000) && bs64.get(1500000) && bs64.count === 4,
        `BitSet cross-part OR count=${bs64.count}`);
    await bs64.and(bs128);
    check(!bs64.get(1) && bs64.get(600000) && !bs64.get(1200000) && bs64.get(1500000) && bs64.count === 2,
        `BitSet cross-part AND count=${bs64.count}`);
    await bs64.xor(bs128);
    check(bs64.count === 0, `BitSet cross-part XOR count=${bs64.count}`);
    bs64.close();
    bs128.close();

    // Scan edge cases + compact + persist + readOnly
    const pDir = mkPath("bitset_ro");
    const bd = new BitSet({ size: 0, path: pDir, partitionSize: 65536 });
    bd.set(10).set(20).set(600000);
    bd.clear(600000);
    await bd.compact();
    const sc = await bd.scan(10, 20, { limit: 1 });
    check(sc.items.length === 1 && sc.items[0] === 10 && !sc.done && sc.nextCursor === 10, "BitSet scan page 1");
    const sc2 = await bd.scan(10, 20, { after: sc.nextCursor, limit: 1 });
    check(sc2.items.length === 1 && sc2.items[0] === 20 && sc2.done, "BitSet scan page 2");
    await mustReject(() => bd.scan(0, 10, { limit: 1.5 }), "BitSet.scan float limit=1.5");
    await bd.persist();
    check(await bd.verify() === true, "BitSet verify");
    bd.close();

    let bClosed = bd;
    if (isDisk) {
        const bRo = BitSet.open({ path: pDir, readOnly: true });
        check(bRo.count === 2 && bRo.get(10) && bRo.get(20), "BitSet readOnly intact");
        mustThrow(() => bRo.set(1), "BitSet readOnly set");
        mustThrow(() => bRo.clear(10), "BitSet readOnly clear");
        mustThrow(() => bRo.flip(10), "BitSet readOnly flip");
        mustThrow(() => bRo.clearAll(), "BitSet readOnly clearAll");
        await mustReject(() => bRo.setMany([1]), "BitSet readOnly setMany");
        await mustReject(() => bRo.or(bs), "BitSet readOnly or");
        await mustReject(() => bRo.compact(), "BitSet readOnly compact");
        bRo.close();
        bClosed = bRo;
    }
    mustThrow(() => bClosed.count, "BitSet closed .count");
    mustThrow(() => bClosed.get(0), "BitSet closed .get");
    bs.close();
});

// ============================================================================
// 7. Fenwick
// ============================================================================
await section("7_Fenwick", async () => {
    mustThrow(() => new Fenwick(), "Fenwick missing n");
    mustThrow(() => new Fenwick(8), "Fenwick positional size rejected");
    mustThrow(() => new Fenwick({ size: -1 }), "Fenwick n=-1");
    mustThrow(() => new Fenwick({ size: NaN }), "Fenwick n=NaN");
    mustThrow(() => new Fenwick({ size: 5.5 }), "Fenwick float n");

    // n=0 empty Fenwick
    const fw0 = new Fenwick({ size: 0 });
    check(fw0.size === 0, "Fenwick({size:0}) size === 0");
    mustThrow(() => fw0.get(0), "Fenwick(0) get(0) throws");
    mustThrow(() => fw0.update(0, 1), "Fenwick(0) update(0) throws");
    check(fw0.lowerBound(0) === 0 && fw0.upperBound(0) === 0, "Fenwick(0) lowerBound/upperBound");
    fw0.clear();
    await fw0.updateMany([], []);
    const ps0 = await fw0.prefixSumMany([]);
    check(ps0.length === 0, "Fenwick(0) prefixSumMany([])");
    fw0.close();

    // Fenwick.from with empty Float64Array(0) & subarray
    const fwEmpty = Fenwick.from({ values: new Float64Array(0) });
    check(fwEmpty.size === 0, "Fenwick.from({values: Float64Array(0)})");
    fwEmpty.close();

    const backing = new Float64Array([99, 1, 2, 3, 4, 88]);
    const sub = new Float64Array(backing.buffer, 8, 4); // [1,2,3,4]
    const fw = Fenwick.from({ values: sub, partitionSize: 65536 });
    check(fw.size === 4 && fw.prefixSum(3) === 10 && fw.rangeQuery(1, 3) === 9, "Fenwick.from subarray");
    // Inverted rangeQuery(lo > hi)
    const invRq = fw.rangeQuery(3, 1);
    check(invRq === 0 || Number.isNaN(invRq), `Fenwick.rangeQuery(3, 1) returned ${invRq}`);
    // lowerBound / upperBound edge cases
    check(fw.lowerBound(0) === 0 && fw.lowerBound(-5) === 0 && fw.lowerBound(10) === 3 && fw.lowerBound(11) === 4,
        `Fenwick lowerBound edges: ${fw.lowerBound(0)},${fw.lowerBound(-5)},${fw.lowerBound(10)},${fw.lowerBound(11)}`);
    check(fw.lowerBound(Infinity) === 4 && fw.lowerBound(-Infinity) === 0, "Fenwick lowerBound ±Infinity");
    mustThrow(() => fw.lowerBound(NaN), "Fenwick lowerBound(NaN)");

    // NaN / Infinity update resilience
    fw.update(1, Infinity);
    check(fw.prefixSum(3) === Infinity, "Fenwick Infinity update");
    fw.clear();
    check(fw.prefixSum(3) === 0, "Fenwick clear resets Infinity");
    fw.update(0, NaN);
    const lbNaN = fw.lowerBound(1);
    check(typeof lbNaN === "number", `Fenwick lowerBound with NaN in tree didn't crash: ${lbNaN}`);

    // Empty TypedArray batch ops + mismatch
    await fw.updateMany(new Uint32Array(0), new Float64Array(0));
    await mustReject(() => fw.updateMany([0], [1, 2]), "Fenwick updateMany mismatch");
    await mustReject(() => fw.rangeQueryMany([0], [0, 1]), "Fenwick rangeQueryMany mismatch");

    // Multi-partition persist + readOnly + closed
    const pDir = mkPath("fw_ro");
    const fwBig = new Fenwick({ size: 12000, path: pDir, partitionSize: 65536 });
    await fwBig.updateMany([0, 6000, 11999], [10, 20, 30]);
    check(fwBig.prefixSum(11999) === 60, "Fenwick multi-partition sum === 60");
    await fwBig.persist();
    check(await fwBig.verify() === true, "Fenwick verify");
    fwBig.close();

    let fwClosed = fwBig;
    if (isDisk) {
        const fwRo = Fenwick.open({ path: pDir, readOnly: true });
        check(fwRo.get(6000) === 20 && fwRo.rangeQuery(0, 11999) === 60, "Fenwick readOnly intact");
        mustThrow(() => fwRo.update(0, 1), "Fenwick readOnly update");
        mustThrow(() => fwRo.clear(), "Fenwick readOnly clear");
        await mustReject(() => fwRo.updateMany([0], [1]), "Fenwick readOnly updateMany");
        fwRo.close();
        fwClosed = fwRo;
    }
    mustThrow(() => fwClosed.size, "Fenwick closed .size");
    mustThrow(() => fwClosed.get(0), "Fenwick closed .get");
    fw.close();
});

// ============================================================================
// 8. SegTree
// ============================================================================
await section("8_SegTree", async () => {
    mustThrow(() => new SegTree(), "SegTree missing n");
    mustThrow(() => new SegTree(8), "SegTree positional size rejected");
    mustThrow(() => new SegTree({ size: 0 }), "SegTree n=0");
    mustThrow(() => new SegTree({ size: -1 }), "SegTree n=-1");
    mustThrow(() => new SegTree({ size: 5, op: "avg" }), "SegTree invalid op");
    mustThrow(() => SegTree.from({ values: [] }), "SegTree.from({values:[]})");
    mustThrow(() => SegTree.from({ values: new Float64Array(0) }), "SegTree.from({values:Float64Array(0)})");

    // Single-element SegTree across sum/min/max + clear() identity
    for (const op of ["sum", "min", "max"]) {
        const st1 = new SegTree({ size: 1, op });
        check(st1.size === 1 && st1.op === op, `SegTree(1, ${op})`);
        st1.update(0, 42);
        check(st1.get(0) === 42 && st1.rangeQuery(0, 0) === 42, `SegTree(1, ${op}) update/query`);
        st1.clear();
        const cleared = st1.get(0);
        const expected = op === "sum" ? 0 : (op === "min" ? Infinity : -Infinity);
        check(cleared === expected, `SegTree(${op}).clear() identity expected ${expected}, got ${cleared}`);
        st1.close();
    }

    // NaN / ±Infinity and lo > hi
    const stMin = SegTree.from({ values: [10, 5, 20, -3, 8], op: "min", partitionSize: 65536 });
    check(stMin.rangeQuery(0, 4) === -3, "SegTree min full");
    const invMin = stMin.rangeQuery(4, 1);
    check(invMin === Infinity, `SegTree min rangeQuery(4, 1) expected Infinity, got ${invMin}`);
    stMin.update(2, NaN);
    const qNaN = stMin.rangeQuery(0, 4);
    check(typeof qNaN === "number", `SegTree min with NaN returned ${qNaN}`);
    await stMin.updateMany(new Uint32Array(0), new Float64Array(0));
    const rqEmpty = await stMin.rangeQueryMany(new Uint32Array(0), new Uint32Array(0));
    check(rqEmpty.length === 0, "SegTree rangeQueryMany empty TypedArrays");

    // Multi-partition persist + readOnly + closed
    const pDir = mkPath("seg_ro");
    const arr = new Float64Array(12000);
    for (let i = 0; i < 12000; i++) arr[i] = i;
    const stBig = SegTree.from({ values: arr, op: "max", path: pDir, partitionSize: 65536 });
    check(stBig.rangeQuery(0, 11999) === 11999, "SegTree multi-part max");
    await stBig.persist();
    check(await stBig.verify() === true, "SegTree verify");
    stBig.close();

    let stClosed = stBig;
    if (isDisk) {
        const stRo = SegTree.open({ path: pDir, readOnly: true });
        check(stRo.rangeQuery(100, 200) === 200, "SegTree readOnly query");
        mustThrow(() => stRo.update(0, 1), "SegTree readOnly update");
        mustThrow(() => stRo.clear(), "SegTree readOnly clear");
        await mustReject(() => stRo.updateMany([0], [1]), "SegTree readOnly updateMany");
        stRo.close();
        stClosed = stRo;
    }
    mustThrow(() => stClosed.size, "SegTree closed .size");
    mustThrow(() => stClosed.get(0), "SegTree closed .get");
    stMin.close();
});

// ============================================================================
// 9. UnionFind
// ============================================================================
await section("9_UnionFind", async () => {
    mustThrow(() => new UnionFind(8), "UnionFind positional size rejected");
    mustThrow(() => new UnionFind({ size: -1 }), "UnionFind n=-1");
    mustThrow(() => new UnionFind({ size: NaN }), "UnionFind n=NaN");
    mustThrow(() => new UnionFind({ size: 5.5 }), "UnionFind float n");

    // n=0
    const uf0 = new UnionFind({ size: 0 });
    check(uf0.size === 0 && uf0.count === 0, "UnionFind(0) empty");
    mustThrow(() => uf0.find(0), "UnionFind(0) find(0)");
    uf0.clear();
    uf0.close();

    // Basic + self-union + double-union + empty TypedArrays
    const uf = new UnionFind({ size: 5000, partitionSize: 65536 });
    check(uf.union(0, 0) === false && uf.count === 5000 && uf.setSize(0) === 1, "UnionFind self-union false");
    check(uf.union(0, 4999) === true && uf.union(0, 4999) === false && uf.setSize(0) === 2 && uf.count === 4999,
        "UnionFind union & duplicate union");
    await uf.unionMany(new Uint32Array(0), new Uint32Array(0));
    const fm0 = await uf.findMany(new Uint32Array(0));
    check(fm0 instanceof Uint32Array && fm0.length === 0, "UnionFind findMany(Uint32Array(0))");

    // Hostile getter calling uf.close() inside findMany(arr) BEFORE line 1054 (!mds_store_is_readonly(obj->st))!
    const ufHostile = new UnionFind({ size: 10 });
    const badArr = [];
    Object.defineProperty(badArr, 0, {
        get() {
            ufHostile.close();
            return 0;
        },
        enumerable: true,
    });
    badArr.length = 1;
    await mustReject(() => ufHostile.findMany(badArr), "UnionFind.findMany hostile getter calling close() must not SIGSEGV");
    if (!ufHostile.closed) ufHostile.close();

    // Persist + readOnly (find/connected/setSize/findMany/connectedMany MUST WORK on readOnly without mutating!)
    const pDir = mkPath("uf_ro");
    const ufDisk = new UnionFind({ size: 2000, path: pDir, partitionSize: 65536 });
    for (let i = 0; i < 1999; i++) ufDisk.union(i, i + 1);
    await ufDisk.persist();
    ufDisk.close();

    let ufClosed = ufDisk;
    if (isDisk) {
        const ufRo = UnionFind.open({ path: pDir, readOnly: true });
        check(ufRo.connected(0, 1999) === true && ufRo.setSize(0) === 2000 && ufRo.find(0) === ufRo.find(1999), "UnionFind readOnly deep chain reads");
        const [r1, r2, r3] = await Promise.all([ufRo.findMany([0, 500, 1999]), ufRo.connectedMany([0], [1999]), ufRo.verify()]);
        check(r1[0] === r1[2] && r2[0] === 1 && r3 === true, "UnionFind readOnly concurrent async reads");
        mustThrow(() => ufRo.union(3, 4), "UnionFind readOnly union");
        mustThrow(() => ufRo.clear(), "UnionFind readOnly clear");
        await mustReject(() => ufRo.unionMany([3], [4]), "UnionFind readOnly unionMany");
        ufRo.close();
        ufClosed = ufRo;
    }
    mustThrow(() => ufClosed.count, "UnionFind closed .count");
    mustThrow(() => ufClosed.find(0), "UnionFind closed .find");
    uf.close();
});

// ============================================================================
// 10. CSRGraph
// ============================================================================
await section("10_CSRGraph", async () => {
    mustThrow(() => new CSRGraph(), "CSRGraph missing args");
    mustThrow(() => new CSRGraph(3, []), "CSRGraph positional args rejected");
    mustThrow(() => new CSRGraph({ nodes: -1, edges: [] }), "CSRGraph negative nodes");
    mustThrow(() => new CSRGraph({ nodes: 3, edges: "not_array" }), "CSRGraph non-array edges");
    mustThrow(() => new CSRGraph({ nodes: 3, edges: [[0, 3]] }), "CSRGraph dst out of range");
    mustThrow(() => new CSRGraph({ nodes: 3, edges: [[-1, 0]] }), "CSRGraph negative src");
    mustThrow(() => new CSRGraph({ nodes: 3, edges: [[0, 1, NaN]] }), "CSRGraph NaN weight");
    mustThrow(() => new CSRGraph({ nodes: 3, edges: [[0, 1]], directed: "yes" }), "CSRGraph non-bool directed");

    // Empty graph (0 nodes)
    const g0 = new CSRGraph({ nodes: 0, edges: [] });
    check(g0.nodes === 0 && g0.edgeCount === 0, "CSRGraph(0, [])");
    const cc0 = await g0.components();
    check(cc0.count === 0 && cc0.labels.length === 0, "CSRGraph(0) components");
    const pr0 = await g0.pagerank();
    check(pr0.length === 0, "CSRGraph(0) pagerank");
    await mustReject(() => g0.bfs(0), "CSRGraph(0) bfs(0)");
    await mustReject(() => g0.dijkstra(0), "CSRGraph(0) dijkstra(0)");
    mustThrow(() => g0.degree(0), "CSRGraph(0) degree(0)");
    g0.close();

    // Self-loops, parallel multi-edges, undirected self-loop, isolated dangling nodes
    const g1 = new CSRGraph({
        nodes: 5,
        edges: [
            [0, 0, 1],
            [0, 1, 5],
            [0, 1, 2],
            [1, 2, 3],
        ],
        directed: false,
        partitionSize: 65536,
    });
    check(g1.nodes === 5 && g1.degree(0) >= 3 && g1.degree(4) === 0, `CSRGraph undirected self-loop & multi-edge deg0=${g1.degree(0)}`);
    const dij1 = await g1.dijkstra(0);
    check(dij1.dist[0] === 0 && dij1.dist[1] === 2 && dij1.dist[2] === 5 && dij1.dist[4] === Infinity,
        `CSRGraph dijkstra multi-edge shortest: ${Array.from(dij1.dist)}`);
    const cc1 = await g1.components();
    check(cc1.count === 3, `CSRGraph components expected 3, got ${cc1.count}`);
    g1.close();

    // Negative edge weight & negative cycle in dijkstra (must NOT infinite-loop or crash!)
    const gNeg = new CSRGraph({ nodes: 3, edges: [[0, 1, -1], [1, 2, -1], [2, 0, -1]], directed: true });
    const negRes = await gNeg.dijkstra(0).catch(e => e);
    check(negRes instanceof Error || (negRes && negRes.dist instanceof Float64Array),
        `CSRGraph dijkstra negative cycle handled: ${negRes instanceof Error ? "rejected: " + negRes.message : "resolved dist=" + Array.from(negRes.dist)}`);
    gNeg.close();

    // Infinity edge weight
    const gInf = new CSRGraph({ nodes: 3, edges: [[0, 1, Infinity], [1, 2, 1]] });
    const infDij = await gInf.dijkstra(0);
    check(infDij.dist[0] === 0 && infDij.dist[1] === Infinity, `CSRGraph Infinity weight dijkstra: ${Array.from(infDij.dist)}`);
    gInf.close();

    // PageRank edge options: damping=0, damping=1, iterations=0, tolerance=0, null options
    const gPr = new CSRGraph({ nodes: 4, edges: [[0, 1], [1, 2], [2, 0]] }); // node 3 is dangling
    const prD0 = await gPr.pagerank({ damping: 0, iterations: 10 });
    check(prD0.length === 4 && Math.abs(prD0[0] - 0.25) < 1e-6, `CSRGraph pagerank damping=0: ${Array.from(prD0)}`);
    const prD1 = await gPr.pagerank({ damping: 1, iterations: 10 });
    check(prD1.length === 4 && Number.isFinite(prD1[0]), "CSRGraph pagerank damping=1 finite");
    const prI0 = await gPr.pagerank({ iterations: 0 });
    check(prI0.length === 4 && Math.abs(prI0[0] - 0.25) < 1e-6, "CSRGraph pagerank iterations=0");
    await mustReject(() => gPr.pagerank({ damping: 1.5 }), "CSRGraph pagerank damping=1.5");
    await mustReject(() => gPr.pagerank({ damping: NaN }), "CSRGraph pagerank damping=NaN");
    await mustReject(() => gPr.pagerank({ tolerance: -1 }), "CSRGraph pagerank tolerance=-1");
    await mustReject(() => gPr.pagerank({ tolerance: Infinity }), "CSRGraph pagerank tolerance=Infinity");

    // Persist + reopen readOnly + 8 concurrent async reads + closed
    const pDir = mkPath("csr_ro");
    const gDisk = new CSRGraph({ nodes: 4, edges: [[0, 1, 2], [1, 2, 3], [2, 3, 4]], path: pDir, partitionSize: 65536 });
    await gDisk.persist();
    check(await gDisk.verify() === true, "CSRGraph verify");
    gDisk.close();

    let gClosed = gDisk;
    if (isDisk) {
        const gRo = CSRGraph.open({ path: pDir, readOnly: true });
        const all8 = await Promise.all([
            gRo.bfs(0), gRo.bfs(1), gRo.dijkstra(0), gRo.dijkstra(1),
            gRo.pagerank(), gRo.components(), gRo.verify(), gRo.bfs(2),
        ]);
        check(all8[0][3] === 3 && all8[2].dist[3] === 9 && all8[6] === true, "CSRGraph 8 concurrent async reads");
        gRo.close();
        gClosed = gRo;
    }
    mustThrow(() => gClosed.nodes, "CSRGraph closed .nodes");
    mustThrow(() => gClosed.degree(0), "CSRGraph closed .degree");
    await mustReject(() => gClosed.bfs(0), "CSRGraph closed .bfs");
    gPr.close();
});

// ============================================================================
// 11. KDTree
// ============================================================================
await section("11_KDTree", async () => {
    mustThrow(() => new KDTree(), "KDTree missing points");
    mustThrow(() => new KDTree([[1, 2]]), "KDTree positional points rejected");
    mustThrow(() => new KDTree({ points: [[1, 2], [3]] }), "KDTree ragged nested array");
    mustThrow(() => new KDTree({ points: [[1, NaN]] }), "KDTree NaN coord");
    mustThrow(() => new KDTree({ points: [[1, Infinity]] }), "KDTree Infinity coord");
    mustThrow(() => new KDTree({ points: [1, 2, 3], dims: 2 }), "KDTree flat len not multiple of dims");
    mustThrow(() => new KDTree({ points: [[1]], dims: 0 }), "KDTree dims=0");
    mustThrow(() => new KDTree({ points: [[1]], dims: 65 }), "KDTree dims=65");
    if (typeof SharedArrayBuffer !== "undefined") {
        mustThrow(() => new KDTree({ points: new Float64Array(new SharedArrayBuffer(32)), dims: 2 }), "KDTree rejects SharedArrayBuffer");
    }

    // Empty KDTree (array and Float64Array(0))
    const kd0 = new KDTree({ points: [], dims: 3 });
    check(kd0.size === 0 && kd0.dims === 3 && kd0.nearest([0, 0, 0]) === -1 && kd0.point(0) === undefined, "KDTree empty");
    const k0res = await kd0.knn([0, 0, 0], 5);
    check(k0res.indices.length === 0 && k0res.distances.length === 0, "KDTree empty knn");
    const r0res = await kd0.radius([0, 0, 0], 10);
    check(r0res.indices.length === 0, "KDTree empty radius");
    const b0res = await kd0.box([0, 0, 0], [1, 1, 1]);
    check(b0res.length === 0, "KDTree empty box");
    kd0.close();

    const kdEmptyF64 = new KDTree({ points: new Float64Array(0), dims: 2 });
    check(kdEmptyF64.size === 0 && kdEmptyF64.dims === 2, "KDTree(Float64Array(0), 2)");
    kdEmptyF64.close();

    // Float32Array with non-zero byteOffset + duplicate identical points
    const f32Backing = new Float32Array([99, 1, 2, 1, 2, 1, 2, 10, 20, 88]);
    const f32Sub = new Float32Array(f32Backing.buffer, 4, 8); // 4 points in 2D
    const kdSub = new KDTree({ points: f32Sub, dims: 2 });
    check(kdSub.size === 4 && kdSub.point(3)[0] === 10 && kdSub.point(3)[1] === 20, "KDTree Float32Array subarray");
    check(kdSub.point(-1) === undefined && kdSub.point(NaN) === undefined && kdSub.point(4) === undefined, "KDTree point OOB/NaN");

    // NaN / Infinity in query vectors!
    mustThrow(() => kdSub.nearest([NaN, 0]), "KDTree.nearest([NaN, 0]) should reject NaN query");
    await mustReject(() => kdSub.knn([NaN, 0], 2), "KDTree.knn([NaN, 0], 2) should reject NaN query");
    await mustReject(() => kdSub.radius([NaN, 0], 1), "KDTree.radius([NaN, 0], 1) should reject NaN query");
    await mustReject(() => kdSub.box([NaN, 0], [1, 1]), "KDTree.box([NaN, 0], [1,1]) should reject NaN query");
    const knnInf = await kdSub.knn([Infinity, 0], 2);
    check(knnInf.indices.length === 2, `KDTree.knn([Inf, 0], 2) len=${knnInf.indices.length}, dists=${Array.from(knnInf.distances)}`);
    const knn0 = await kdSub.knn([1, 2], 0);
    check(knn0.indices.length === 0 && knn0.distances.length === 0, "KDTree.knn k=0");
    const knnMany0 = await kdSub.knnMany([], 2);
    check(knnMany0.indices.length === 0, "KDTree.knnMany([])");
    const radInf = await kdSub.radius([0, 0], Infinity);
    check(radInf.indices.length === 4, `KDTree.radius(Inf) len=${radInf.indices.length}`);
    const boxInv = await kdSub.box([10, 20], [0, 0]);
    check(boxInv.length === 0, `KDTree.box(lo > hi) len=${boxInv.length}`);
    await mustReject(() => kdSub.radius([0, 0], -1), "KDTree.radius(-1)");
    await mustReject(() => kdSub.radius([0, 0], NaN), "KDTree.radius(NaN)");
    kdSub.close();

    // 64D + 500 duplicate points + multi-partition persist + reopen readOnly + closed
    const pDir = mkPath("kd_64d");
    const pts = [];
    for (let i = 0; i < 300; i++) {
        const p = new Array(64).fill(i < 200 ? 1.0 : i * 0.1);
        pts.push(p);
    }
    const kd64 = new KDTree({ points: pts, path: pDir, partitionSize: 65536 });
    check(kd64.size === 300 && kd64.dims === 64, "KDTree 64D with 200 duplicates");
    const k64 = await kd64.knn(new Array(64).fill(1.0), 5);
    check(k64.indices.length === 5 && k64.distances[0] === 0, "KDTree 64D knn duplicate dist=0");
    await kd64.persist();
    check(await kd64.verify() === true, "KDTree 64D verify");
    kd64.close();

    let kdClosed = kd64;
    if (isDisk) {
        const kdRo = KDTree.open({ path: pDir, readOnly: true });
        check(kdRo.size === 300 && kdRo.dims === 64, "KDTree readOnly");
        kdRo.close();
        kdClosed = kdRo;
    }
    mustThrow(() => kdClosed.size, "KDTree closed .size");
    mustThrow(() => kdClosed.nearest(new Array(64).fill(0)), "KDTree closed .nearest");
});

// ============================================================================
// 12. BKDTree
// ============================================================================
await section("12_BKDTree", async () => {
    mustThrow(() => new BKDTree(), "BKDTree missing values");
    mustThrow(() => new BKDTree([1]), "BKDTree positional values rejected");
    mustThrow(() => new BKDTree({ values: [1], type: "bad" }), "BKDTree invalid type");
    mustThrow(() => new BKDTree({ values: [1], dims: 5 }), "BKDTree dims=5");
    mustThrow(() => new BKDTree({ values: [1], leafSize: 1 }), "BKDTree leafSize=1");
    mustThrow(() => new BKDTree({ values: [1], leafSize: 65537 }), "BKDTree leafSize=65537");
    mustThrow(() => new BKDTree({ values: ["1.2.3.4"], type: "ip", dims: 2 }), "BKDTree ip dims=2");
    mustThrow(() => new BKDTree({ values: [[0, 0]], type: "latlon", dims: 3 }), "BKDTree latlon dims=3");
    mustThrow(() => new BKDTree({ values: [[91, 0]], type: "latlon" }), "BKDTree lat > 90");
    mustThrow(() => new BKDTree({ values: [[0, 181]], type: "latlon" }), "BKDTree lon > 180");
    mustThrow(() => new BKDTree({ values: [1, 2], docIds: [0] }), "BKDTree docIds length mismatch");

    // Inconsistent nested row lengths (extra elements in row 1!)
    mustThrow(() => new BKDTree({ values: [[1, 2], [3, 4, 5]] }), "BKDTree inconsistent row length (row 1 longer than row 0)");

    // Empty BKDTree (Array & empty TypedArrays)
    const bkdEmpty = new BKDTree({ values: [] });
    check(bkdEmpty.size === 0 && (await bkdEmpty.rangeCount(-Infinity, Infinity)) === 0, "BKDTree empty");
    bkdEmpty.close();
    const bkdEmptyF64 = new BKDTree({ values: new Float64Array(0) });
    check(bkdEmptyF64.size === 0, "BKDTree(Float64Array(0))");
    bkdEmptyF64.close();
    const bkdEmptyI64 = new BKDTree({ values: new BigInt64Array(0), type: "i64" });
    check(bkdEmptyI64.size === 0, "BKDTree(BigInt64Array(0), i64)");
    bkdEmptyI64.close();

    // f64 with NaN, -0, +0, ±Infinity
    const bkdF = new BKDTree({ values: [-Infinity, -0, +0, 1.5, Infinity, NaN], leafSize: 2 });
    const fAll = await bkdF.range(-Infinity, Infinity);
    check(fAll.length >= 5, `BKDTree f64 range(-Inf, Inf) got ${fAll.length} docs (incl/excl NaN)`);
    const fInv = await bkdF.range(10, -10);
    check(fInv.length === 0, "BKDTree f64 inverted range");
    await mustReject(() => bkdF.cidr("10.0.0.0/8"), "BKDTree f64 cidr rejects");
    await mustReject(() => bkdF.box(0, 10, 0, 10), "BKDTree f64 box rejects");
    await mustReject(() => bkdF.distance(0, 0, 1000), "BKDTree f64 distance rejects");
    bkdF.close();

    // i64 boundaries: INT64_MIN, INT64_MAX, out-of-range BigInt
    const I64_MIN = -(1n << 63n);
    const I64_MAX = (1n << 63n) - 1n;
    mustThrow(() => new BKDTree({ values: [1n << 63n], type: "i64" }), "BKDTree i64 2^63 rejected");
    mustThrow(() => new BKDTree({ values: [I64_MIN - 1n], type: "i64" }), "BKDTree i64 INT64_MIN-1 rejected");
    const bkdI = new BKDTree({ values: [I64_MIN, -1n, 0n, 1n, I64_MAX], type: "i64", docIds: [10, 20, 30, 40, 50], leafSize: 2 });
    const iAll = await bkdI.range(-Infinity, Infinity);
    check(iAll.length === 5, `BKDTree i64 range(-Inf, Inf) got ${iAll.length}`);
    const iSub = await bkdI.range(I64_MIN, 0n);
    check(iSub.length === 3, `BKDTree i64 range(MIN, 0n) got ${iSub.length}`);
    bkdI.close();

    // IP type: IPv4, IPv6, mapped, /0, /32, /128, invalid CIDR
    const bkdIp = new BKDTree({ values: ["10.0.0.1", "10.0.0.255", "192.168.1.1", "::1", "2001:db8::1"], type: "ip", leafSize: 2 });
    check((await bkdIp.cidr("10.0.0.0/24")).length === 2, "BKDTree ip /24");
    check((await bkdIp.cidr("10.0.0.1/32")).length === 1, "BKDTree ip /32");
    check((await bkdIp.cidr("0.0.0.0/0")).length === 3, "BKDTree ip IPv4 /0 matches all IPv4");
    check((await bkdIp.cidr("::/0")).length === 5, "BKDTree ip IPv6 ::/0 matches all IPv4+IPv6");
    check((await bkdIp.cidr("::1/128")).length === 1, "BKDTree ip ::1/128");
    await mustReject(() => bkdIp.cidr("10.0.0.1/33"), "BKDTree ip invalid /33");
    await mustReject(() => bkdIp.cidr("::1/129"), "BKDTree ip invalid /129");
    await mustReject(() => bkdIp.cidr("not_an_ip/8"), "BKDTree ip malformed CIDR");
    bkdIp.close();

    // latlon type: poles, antimeridian, distance 0 and 1e12, inverted box, persist + reopen
    const pDir = mkPath("bkd_geo");
    const bkdGeo = new BKDTree({
        values: [[0, 0], [90, 0], [-90, 0], [0, 179.9], [0, -179.9], [37.7749, -122.4194]],
        type: "latlon",
        leafSize: 2,
        path: pDir,
        partitionSize: 65536,
    });
    check((await bkdGeo.distance(0, 0, 0)).length === 1, "BKDTree latlon distance=0 matches exact point");
    check((await bkdGeo.distance(0, 0, 1e12)).length === 6, "BKDTree latlon distance=1e12 matches whole Earth");
    const antiDist = await bkdGeo.distance(0, 179.95, 25000); // ~25km spans antimeridian!
    check(antiDist.length === 2, `BKDTree latlon antimeridian distance expected 2, got ${antiDist.length}`);
    const invBox = await bkdGeo.box(50, 10, 0, 10);
    check(invBox.length === 0, `BKDTree latlon minLat > maxLat expected 0, got ${invBox.length}`);
    await bkdGeo.persist();
    check(await bkdGeo.verify() === true, "BKDTree geo verify");
    bkdGeo.close();

    let bkdClosed = bkdGeo;
    if (isDisk) {
        const bkdRo = BKDTree.open({ path: pDir, readOnly: true });
        check(bkdRo.size === 6 && bkdRo.type === "latlon" && bkdRo.dims === 2 && bkdRo.leafSize === 2, "BKDTree readOnly");
        bkdRo.close();
        bkdClosed = bkdRo;
    }
    mustThrow(() => bkdClosed.size, "BKDTree closed .size");
    await mustReject(() => bkdClosed.box(0, 1, 0, 1), "BKDTree closed .box");
});

// ============================================================================
// 13. SuffixArray
// ============================================================================
await section("13_SuffixArray", async () => {
    mustThrow(() => new SuffixArray(), "SuffixArray missing text");
    mustThrow(() => new SuffixArray("abc"), "SuffixArray positional text rejected");
    mustThrow(() => new SuffixArray({ text: 12345 }), "SuffixArray numeric text");
    if (typeof SharedArrayBuffer !== "undefined") {
        mustThrow(() => new SuffixArray({ text: new Uint8Array(new SharedArrayBuffer(8)) }), "SuffixArray rejects SharedArrayBuffer");
    }

    // non-bool cache & positional reject
    mustThrow(() => new SuffixArray("abc", null), "SuffixArray positional (text, null) rejected");
    mustThrow(() => new SuffixArray({ text: "abc", cache: "yes" }), "SuffixArray non-bool cache should reject");

    // Empty string & empty Uint8Array(0)
    const saEmpty = new SuffixArray({ text: "" });
    check(saEmpty.length === 0 && saEmpty.count("a") === 0 && saEmpty.count("") === 0 && saEmpty.longestRepeat() === undefined,
        `SuffixArray('') empty: len=${saEmpty.length}, cnt('')=${saEmpty.count("")}`);
    check((await saEmpty.array()).length === 0 && (await saEmpty.lcp()).length === 0 && (await saEmpty.find("a")).length === 0,
        "SuffixArray('') array/lcp/find");
    saEmpty.close();

    const saEmptyU8 = new SuffixArray({ text: new Uint8Array(0) });
    check(saEmptyU8.length === 0 && saEmptyU8.count(new Uint8Array(0)) === 0, "SuffixArray(Uint8Array(0))");
    saEmptyU8.close();

    // Single char
    const sa1 = new SuffixArray({ text: "a" });
    check(sa1.length === 1 && sa1.count("a") === 1 && sa1.count("aa") === 0 && sa1.longestRepeat() === undefined, "SuffixArray('a')");
    sa1.close();

    // Binary with embedded NUL 0x00 and 0xFF bytes + subarray view
    const binBacking = new Uint8Array([99, 0, 255, 0, 255, 1, 0, 255, 88]);
    const binSub = new Uint8Array(binBacking.buffer, 1, 7); // [0, 255, 0, 255, 1, 0, 255]
    const saBin = new SuffixArray({ text: binSub, cache: false });
    check(saBin.length === 7 && saBin.count(new Uint8Array([0, 255])) === 3, `SuffixArray binary NUL/0xFF count=${saBin.count(new Uint8Array([0, 255]))}`);
    const binPos = await saBin.find(new Uint8Array([0, 255]));
    check(binPos.length === 3, `SuffixArray binary find len=${binPos.length}`);
    const binLr = saBin.longestRepeat();
    check(binLr && binLr.length === 2, `SuffixArray binary longestRepeat=${JSON.stringify(binLr)}`);
    saBin.close();

    // UTF-8 multi-byte / astral-plane emoji consistency (shared leading UTF-8 bytes 0xF0 0x9F!)
    const saAstral = new SuffixArray({ text: "😀𐐷" }); // U+1F600 (F0 9F 98 80) + U+10437 (F0 90 90 B7) -> share 0xF0 byte ONLY, 0 UTF-16 units in common!
    const astSa = await saAstral.array();
    const astLcp = await saAstral.lcp();
    const astLr = saAstral.longestRepeat();
    check(saAstral.length === 4, `SuffixArray('😀𐐷') length=${saAstral.length}`);
    check(astLr === undefined, `SuffixArray('😀𐐷') has NO repeated UTF-16 substring, got longestRepeat=${JSON.stringify(astLr)}`);
    check(Array.from(astLcp).every(x => x === 0), `SuffixArray('😀𐐷') lcp should be all 0s, got ${Array.from(astLcp)}`);
    // What about "🚀🔥" (U+1F680 = D83D DE80, U+1F525 = D83D DD25 -> share high surrogate D83D, 2 UTF-8 bytes F0 9F)
    const saEmoji2 = new SuffixArray({ text: "🚀🔥" });
    const e2Lcp = await saEmoji2.lcp();
    const e2Lr = saEmoji2.longestRepeat();
    check(Array.from(e2Lcp).every(x => x <= 2), `SuffixArray('🚀🔥') lcp=${Array.from(e2Lcp)}, lr=${JSON.stringify(e2Lr)}`);
    saAstral.close();
    saEmoji2.close();

    const saUtf = new SuffixArray({ text: "🚀ab🚀ab" });
    check(saUtf.count("🚀") === 2, `SuffixArray emoji count=${saUtf.count("🚀")}`);
    const utfPos = await saUtf.find("🚀");
    check(utfPos.length === 2 && utfPos[0] === 0 && utfPos[1] === 4, `SuffixArray emoji find UTF-16 offsets expected [0,4], got ${JSON.stringify(utfPos)}`);
    check(saUtf.count("") === 0 || saUtf.count("") === saUtf.length, `SuffixArray count("")=${saUtf.count("")}`);
    const cmEmpty = await saUtf.countMany([]);
    check(cmEmpty instanceof Uint32Array && cmEmpty.length === 0, "SuffixArray countMany([])");
    saUtf.close();

    // Large 80KB repetitive text across 64KB partitions + persist + readOnly + closed
    const pDir = mkPath("sa_big");
    const bigTxt = "ab".repeat(40000);
    const saBig = new SuffixArray({ text: bigTxt, path: pDir, partitionSize: 65536 });
    check(saBig.length === 80000 && saBig.count("abab") === 39999, `SuffixArray 80KB repetitive count=${saBig.count("abab")}`);
    const lrBig = saBig.longestRepeat();
    check(lrBig && lrBig.length === 79998, `SuffixArray 80KB longestRepeat=${JSON.stringify(lrBig)}`);
    await saBig.persist();
    check(await saBig.verify() === true, "SuffixArray verify");
    saBig.close();

    let saClosed = saBig;
    if (isDisk) {
        const saRo = SuffixArray.open({ path: pDir, readOnly: true });
        check(saRo.length === 80000 && saRo.count("baba") === 39998, "SuffixArray readOnly");
        saRo.close();
        saClosed = saRo;
    }
    mustThrow(() => saClosed.length, "SuffixArray closed .length");
    mustThrow(() => saClosed.count("a"), "SuffixArray closed .count");
    await mustReject(() => saClosed.find("a"), "SuffixArray closed .find");
});

// ============================================================================
// 14. RStarTree
// ============================================================================
await section("14_RStarTree", async () => {
    mustThrow(() => new RStarTree(2), "RStarTree positional dims rejected");
    mustThrow(() => new RStarTree({ dims: 0 }), "RStarTree dims=0");
    mustThrow(() => new RStarTree({ dims: 9 }), "RStarTree dims=9");
    mustThrow(() => new RStarTree({ dims: 2.5 }), "RStarTree float dims");

    // Empty RStarTree ops
    const rt = new RStarTree({ dims: 2, partitionSize: 65536 });
    check(rt.size === 0 && rt.dims === 2, "RStarTree empty");
    check(rt.remove([0, 0], [1, 1], 1) === false, "RStarTree empty remove");
    check((await rt.search([0, 0], [1, 1])).length === 0, "RStarTree empty search");
    check((await rt.nearest([0, 0], 5)).length === 0, "RStarTree empty nearest");
    await mustReject(() => rt.nearest([0, 0], 0), "RStarTree nearest k=0");
    await mustReject(() => rt.nearest([0, 0], 100001), "RStarTree nearest k=100001");

    // Invalid coords / IDs / inverted box lo > hi
    mustThrow(() => rt.insert([NaN, 0], [1, 1], 1), "RStarTree NaN coord");
    mustThrow(() => rt.insert([0, 0], [Infinity, 1], 1), "RStarTree Inf coord");
    mustThrow(() => rt.insert([0], [1, 1], 1), "RStarTree dim mismatch");
    mustThrow(() => rt.insert([0, 0], [1, 1], -1), "RStarTree negative id");
    mustThrow(() => rt.insert([0, 0], [1, 1], 1.5), "RStarTree float id");
    mustThrow(() => rt.insert([0, 0], [1, 1], 2 ** 53), "RStarTree unsafe id 2^53");
    // Inverted box lo > hi!
    mustThrow(() => rt.insert([10, 10], [0, 0], 99), "RStarTree insert inverted box lo > hi");

    // MAX_SAFE_INTEGER id & id=0 & duplicate entries
    rt.insert([0, 0], [1, 1], 0);
    rt.insert([0, 0], [1, 1], Number.MAX_SAFE_INTEGER);
    rt.insert([0, 0], [1, 1], Number.MAX_SAFE_INTEGER);
    const sDup = await rt.search([0, 0], [1, 1]);
    check(sDup.includes(0) && sDup.includes(Number.MAX_SAFE_INTEGER), `RStarTree id=0 and MAX_SAFE_INTEGER: ${JSON.stringify(sDup)}`);
    rt.close();

    // 8D RStarTree stress test + degenerate point boxes
    const rt8 = new RStarTree({ dims: 8, partitionSize: 65536 });
    for (let i = 0; i < 300; i++) {
        const pt = new Array(8).fill(i);
        rt8.insert(pt, pt, i); // degenerate point box lo === hi
    }
    check(rt8.size === 300 && rt8.dims === 8, "RStarTree 8D degenerate point boxes");
    const s8 = await rt8.search(new Array(8).fill(100), new Array(8).fill(105));
    check(s8.length === 6, `RStarTree 8D point search expected 6, got ${s8.length}`);
    rt8.close();

    // 2D RStarTree + massive churn (1200 insert -> remove all -> verify empty -> reinsert -> compact -> persist -> readOnly)
    const pDir = mkPath("rstar_churn");
    const rt2 = new RStarTree({ dims: 2, path: pDir, partitionSize: 65536 });
    for (let i = 0; i < 1200; i++) {
        rt2.insert([i, i], [i + 2, i + 2], i);
    }
    check(rt2.size === 1200 && rt2.height >= 2, `RStarTree 1200 size=${rt2.size}, height=${rt2.height}`);
    for (let i = 0; i < 1200; i++) {
        check(rt2.remove([i, i], [i + 2, i + 2], i) === true, `RStarTree remove ${i}`);
    }
    check(rt2.size === 0, `RStarTree empty after removing all 1200: size=${rt2.size}, height=${rt2.height}`);
    check((await rt2.search([-1e9, -1e9], [1e9, 1e9])).length === 0, "RStarTree search empty after full remove");
    await rt2.compact();
    for (let i = 0; i < 200; i++) rt2.insert([i * 10, 0], [i * 10 + 5, 5], i + 10000);
    check(rt2.size === 200, "RStarTree reinsert after full wipe + compact");
    const nn = await rt2.nearest([102, 2], 3);
    check(nn.length === 3 && nn[0].id === 10010 && nn[0].distance === 0, `RStarTree nearest=${JSON.stringify(nn)}`);
    await rt2.persist();
    check(await rt2.verify() === true, "RStarTree verify");
    rt2.close();

    let rtClosed = rt2;
    if (isDisk) {
        const rtRo = RStarTree.open({ path: pDir, readOnly: true });
        check(rtRo.size === 200 && (await rtRo.search([100, 0], [105, 5])).includes(10010), "RStarTree readOnly");
        mustThrow(() => rtRo.insert([0, 0], [1, 1], 1), "RStarTree readOnly insert");
        mustThrow(() => rtRo.remove([0, 0], [1, 1], 1), "RStarTree readOnly remove");
        await mustReject(() => rtRo.compact(), "RStarTree readOnly compact");
        rtRo.close();
        rtClosed = rtRo;
    }
    mustThrow(() => rtClosed.size, "RStarTree closed .size");
    await mustReject(() => rtClosed.search([0, 0], [1, 1]), "RStarTree closed .search");
});

// ============================================================================
// 15. RangeSet
// ============================================================================
await section("15_RangeSet", async () => {
    const rs = new RangeSet({ partitionSize: 65536 });
    check(rs.size === 0 && rs.measure === 0 && rs.contains(0) === false && rs.encloses(0, 1) === false && rs.intersects(0, 1) === false,
        "RangeSet empty");
    check((await rs.ranges()).length === 0, "RangeSet empty ranges");
    const cEmpty = await rs.complement(0, 10);
    check(cEmpty.length === 1 && cEmpty[0][0] === 0 && cEmpty[0][1] === 10, "RangeSet empty complement");
    const sEmpty = await rs.scan();
    check(sEmpty.items.length === 0 && sEmpty.done === true, "RangeSet empty scan");

    // NaN / inverted / degenerate lo >= hi
    mustThrow(() => rs.add(NaN, 1), "RangeSet add(NaN, 1)");
    mustThrow(() => rs.add(0, NaN), "RangeSet add(0, NaN)");
    mustThrow(() => rs.remove(NaN, 1), "RangeSet remove(NaN, 1)");
    mustThrow(() => rs.encloses(NaN, 1), "RangeSet encloses(NaN, 1)");
    mustThrow(() => rs.intersects(NaN, 1), "RangeSet intersects(NaN, 1)");
    await mustReject(() => rs.complement(NaN, 1), "RangeSet complement(NaN, 1)");
    check(rs.contains(NaN) === false && rs.contains("5") === false, "RangeSet contains(NaN/'5') returns false");

    // Empty/inverted intervals: lo === hi and lo > hi
    rs.add(5, 5);
    rs.add(10, 5);
    check(rs.size === 0 && rs.measure === 0, `RangeSet add(5,5)/add(10,5) should be no-op, size=${rs.size}`);
    check(rs.encloses(5, 5) === true || rs.encloses(5, 5) === false, `RangeSet encloses(5,5)=${rs.encloses(5, 5)}`);
    check(rs.intersects(5, 5) === false && rs.intersects(10, 5) === false, "RangeSet intersects empty/inverted false");
    check((await rs.complement(10, 5)).length === 0 && (await rs.complement(5, 5)).length === 0, "RangeSet complement empty/inverted");

    // -0 vs +0 and ±Infinity intervals!
    rs.add(-0, 1);
    check(rs.contains(0) && rs.contains(-0) && rs.measure === 1, "RangeSet [-0, 1)");
    rs.clear();
    rs.add(-Infinity, Infinity);
    check(rs.size === 1 && rs.measure === Infinity && rs.contains(0) && rs.contains(-1e300) && rs.contains(1e300),
        `RangeSet [-Inf, Inf] size=${rs.size}, measure=${rs.measure}`);
    rs.remove(0, 10);
    const infRanges = await rs.ranges();
    check(infRanges.length === 2 && infRanges[0][0] === -Infinity && infRanges[0][1] === 0
        && infRanges[1][0] === 10 && infRanges[1][1] === Infinity,
        `RangeSet [-Inf,Inf] minus [0,10]: ${JSON.stringify(infRanges)}`);
    check(rs.measure === Infinity, `RangeSet measure after removing [0,10] from [-Inf,Inf]: ${rs.measure}`);
    const infComp = await rs.complement(-5, 15);
    check(infComp.length === 1 && infComp[0][0] === 0 && infComp[0][1] === 10, `RangeSet complement across Inf: ${JSON.stringify(infComp)}`);

    // scan with null options (check consistency with BTree.scan/BitSet.scan)
    try {
        const scNull = await rs.scan(undefined, undefined, null);
        check(scNull && Array.isArray(scNull.items), "RangeSet.scan(undef, undef, null) accepted like BTree/BitSet");
    } catch (e) {
        check(false, `RangeSet.scan(undef, undef, null) threw ${e.name}: ${e.message}`);
    }
    rs.close();

    // Churn + compact + persist + reopen readOnly + verify
    const pDir = mkPath("rset_churn");
    const rs2 = new RangeSet({ path: pDir, partitionSize: 65536 });
    for (let i = 0; i < 1500; i++) rs2.add(i * 4, i * 4 + 2);
    check(rs2.size === 1500 && rs2.measure === 3000, `RangeSet 1500 intervals: size=${rs2.size}, measure=${rs2.measure}`);
    // Coalesce all into 1
    rs2.add(0, 6000);
    check(rs2.size === 1 && rs2.measure === 6000, `RangeSet coalesced to 1: size=${rs2.size}`);
    // Punch 500 holes
    for (let i = 0; i < 500; i++) rs2.remove(i * 10 + 2, i * 10 + 5);
    check(rs2.size === 501 && rs2.measure === 4500, `RangeSet 500 holes: size=${rs2.size}, measure=${rs2.measure}`);
    await rs2.compact();
    await rs2.persist();
    check(await rs2.verify() === true, "RangeSet verify");
    rs2.close();

    let rsClosed = rs2;
    if (isDisk) {
        const rsRo = RangeSet.open({ path: pDir, readOnly: true });
        check(rsRo.size === 501 && rsRo.measure === 4500, "RangeSet readOnly intact");
        mustThrow(() => rsRo.add(0, 1), "RangeSet readOnly add");
        mustThrow(() => rsRo.remove(0, 1), "RangeSet readOnly remove");
        mustThrow(() => rsRo.clear(), "RangeSet readOnly clear");
        await mustReject(() => rsRo.compact(), "RangeSet readOnly compact");
        rsRo.close();
        rsClosed = rsRo;
    }
    mustThrow(() => rsClosed.size, "RangeSet closed .size");
    mustThrow(() => rsClosed.measure, "RangeSet closed .measure");
    await mustReject(() => rsClosed.ranges(), "RangeSet closed .ranges");
});

// ============================================================================
// 16. CONCURRENCY, LOCKING, DROPPED HANDLES & EVICTCOLD RACE STRESS
// ============================================================================
await section("16_concurrency_locking_evict", async () => {
    const pDir = mkPath("conc_bt");
    const bt = new BTree({ path: pDir, partitionSize: 65536, maxResidentBytes: 65536 });
    const big = "C".repeat(400);
    for (let i = 0; i < 800; i++) bt.set(i, big + i);
    await bt.persist();

    // 8 concurrent async reads on same instance
    const reads8 = await Promise.all(Array.from({ length: 8 }, (_, k) => bt.scan(k * 100, (k + 1) * 100 - 1)));
    check(reads8.every(r => r.items.length === 100), "8 concurrent BTree.scan reads all complete intact");

    // Concurrent sync write + async read + async compact + async persist MUST serialize safely (0 races/crashes!),
    // while close() during an in-flight async op MUST still throw busy!
    const inFlightRead = bt.scan(0, 799);
    mustThrow(() => bt.close(), "close() while async read in flight throws busy");
    bt.set(9999, "conc_set_during_scan");
    const compactProm = bt.compact();
    const [doneRead] = await Promise.all([inFlightRead, compactProm]);
    check(doneRead.items.length >= 800, "In-flight read completed cleanly alongside sync write and compact");
    check(bt.get(9999) === "conc_set_during_scan", "Concurrent set persisted cleanly");

    // Concurrent sync read & sync write & async scan while async persist() is in flight -> ALL succeed safely!
    bt.set(801, "dirty");
    const inFlightWrite = bt.persist();
    mustThrow(() => bt.close(), "close() while async persist in flight throws busy");
    check(bt.get(0) === big + 0, "Sync read during async persist succeeds cleanly");
    bt.set(802, "x");
    const scanDuringPersist = await bt.scan(0, 10);
    await inFlightWrite;
    check(scanDuringPersist.items.length === 11, "Async scan during async persist succeeded");
    check(bt.get(802) === "x", "Sync write during async persist succeeded");
    check(await bt.verify() === true, "Verify clean after concurrent scan/set/compact/persist storm");

    // Stress evictCold() concurrently with async reads (both use read lock in mmapds-offload.c!)
    const evictRace = await Promise.all([
        bt.evictCold(),
        bt.scan(0, 199),
        bt.evictCold(),
        bt.scan(200, 399),
        bt.getMany([0, 100, 200, 300, 400, 500, 600, 700]),
        bt.verify(),
    ]);
    check(evictRace[1].items.length === 200 && evictRace[3].items.length === 200 && evictRace[5] === true,
        "Concurrent evictCold() + scan() + getMany() + verify() completed without crash");
    bt.close();

    // Dropped handles across multiple classes
    const dh1 = await (new BTree()).set(1, "ok").scan();
    const dh2 = await (new BloomFilter({ bits: 1024 })).add("k").mayContainMany(["k"]);
    const dh3 = await (new CSRGraph({ nodes: 3, edges: [[0, 1], [1, 2]] })).bfs(0);
    const dh4 = await (new KDTree({ points: [[0, 0], [3, 4]] })).knn([0, 0], 2);
    const dh5 = await (new SuffixArray({ text: "banana" })).find("ana");
    const dh6 = await (new RStarTree({ dims: 2 })).insert([0, 0], [1, 1], 7).search([0, 0], [1, 1]);
    const dh7 = await (new RangeSet()).add(1, 5).ranges();
    check(dh1.items.length === 1 && dh2[0] === 1 && dh3[2] === 2 && dh4.indices.length === 2
        && dh5.length === 2 && dh6[0] === 7 && dh7.length === 1,
        "Dropped-handle async calls across 7 classes all resolved without UAF");
});

// ============================================================================
// 17. DISK CORRUPTION RESILIENCE & TYPE CONFUSION
// ============================================================================
await section("17_disk_corruption_and_type_confusion", async () => {
    if (!isDisk) {
        mustThrow(() => BTree.open({ path: mkPath("does_not_exist") }), "BTree.open non-existent path rejects");
        return;
    }
    // Prepare clean persisted BTree
    const srcDir = mkPath("corrupt_src");
    const bt = new BTree({ path: srcDir, partitionSize: 65536 });
    for (let i = 0; i < 300; i++) bt.set(i, "payload_" + i + "_" + "A".repeat(80));
    await bt.persist({ full: true });
    bt.close();

    // 17a. Type confusion: open BTree directory with wrong classes!
    mustThrow(() => BloomFilter.open({ path: srcDir }), "BloomFilter.open on BTree dir must reject");
    mustThrow(() => RangeSet.open({ path: srcDir }), "RangeSet.open on BTree dir must reject");
    mustThrow(() => CSRGraph.open({ path: srcDir }), "CSRGraph.open on BTree dir must reject");
    mustThrow(() => SuffixArray.open({ path: srcDir }), "SuffixArray.open on BTree dir must reject");
    mustThrow(() => RStarTree.open({ path: srcDir }), "RStarTree.open on BTree dir must reject");

    // Helper to clone srcDir for destructive corruption tests
    async function cloneDir(tag) {
        const dst = mkPath(tag);
        await fs.makeDir(dst, { recursive: true });
        for (const ent of fs.readDir(srcDir)) {
            if (!ent.isFile) continue;
            const sp = srcDir.join(ent.name);
            const dp = dst.join(ent.name);
            const bytes = new fs.File(sp).readBytes();
            new fs.File(dp).writeBytes(bytes);
        }
        return dst;
    }

    // 17b. Corrupt magic byte in BOTH A/B superblock slots of meta.mds
    const dMagic = await cloneDir("corrupt_magic");
    {
        const f = new fs.File(dMagic.join("meta.mds"));
        const b = f.readBytes();
        b[0] ^= 0xFF;
        b[4096] ^= 0xFF;
        f.writeBytes(b);
        mustThrow(() => BTree.open({ path: dMagic }), "Corrupt both A/B meta.mds magics rejected by open()");
    }

    // 17c. Corrupt byte in BOTH A/B superblock headers + directory entry (CRC mismatch)
    const dMetaCrc = await cloneDir("corrupt_meta_crc");
    {
        const f = new fs.File(dMetaCrc.join("meta.mds"));
        const b = f.readBytes();
        b[64] ^= 0x55;
        b[4096 + 64] ^= 0x55;
        f.writeBytes(b);
        mustThrow(() => BTree.open({ path: dMetaCrc }), "Corrupt both A/B meta.mds body/CRC rejected by open()");
    }

    // 17d. Truncate meta.mds to 0 bytes and 16 bytes
    const dTrunc0 = await cloneDir("corrupt_trunc0");
    {
        new fs.File(dTrunc0.join("meta.mds")).writeBytes(new Uint8Array(0));
        mustThrow(() => BTree.open({ path: dTrunc0 }), "Truncated 0-byte meta.mds rejected by open()");
    }
    const dTrunc16 = await cloneDir("corrupt_trunc16");
    {
        new fs.File(dTrunc16.join("meta.mds")).writeBytes(new Uint8Array(16));
        mustThrow(() => BTree.open({ path: dTrunc16 }), "Truncated 16-byte meta.mds rejected by open()");
    }

    // 17e. Corrupt a byte inside s00000000.part (data payload -> verify() must return false, no crash!)
    const dPartFlip = await cloneDir("corrupt_part_flip");
    {
        const f = new fs.File(dPartFlip.join("s00000000.part"));
        const b = f.readBytes();
        b[128] ^= 0xAA;
        f.writeBytes(b);
        let opened = null;
        try {
            opened = BTree.open({ path: dPartFlip, readOnly: true });
        } catch (e) {
            opened = null;
        }
        if (opened) {
            const v = await opened.verify();
            check(v === false, `Corrupt s00000000.part verify() expected false, got ${v}`);
            opened.close();
        } else {
            passed++; // Rejected on open() cleanly
        }
    }

    // 17f. Corrupt s00000000.part and open with preload: true (must reject cleanly!)
    const dPartPreload = await cloneDir("corrupt_part_preload");
    {
        const f = new fs.File(dPartPreload.join("s00000000.part"));
        const b = f.readBytes();
        b[256] ^= 0xFF;
        f.writeBytes(b);
        let opened = null;
        try {
            opened = BTree.open({ path: dPartPreload, readOnly: true, preload: true });
        } catch (e) {
            opened = null;
        }
        if (opened) {
            const v = await opened.verify();
            check(v === false, `Corrupt s00000000.part (preload) verify() expected false, got ${v}`);
            opened.close();
        } else {
            passed++;
        }
    }

    // 17g. Truncate s00000000.part to 100 bytes
    const dPartTrunc = await cloneDir("corrupt_part_trunc");
    {
        new fs.File(dPartTrunc.join("s00000000.part")).writeBytes(new Uint8Array(100));
        let opened = null;
        try {
            opened = BTree.open({ path: dPartTrunc, readOnly: true });
        } catch (e) {
            opened = null;
        }
        if (opened) {
            const v = await opened.verify();
            check(v === false, `Truncated s00000000.part verify() expected false, got ${v}`);
            opened.close();
        } else {
            passed++;
        }
    }

    // 17h. Non-existent path open()
    mustThrow(() => BTree.open({ path: mkPath("does_not_exist") }), "BTree.open non-existent path rejects");
});

// Cleanup
__kitS.end();
try {
    await fs.removeAll(new fs.Path(tmpRoot));
} catch (_) {}
cleanup();

print(`\n========================================`);
print(`TORTURE_1 SUMMARY: ${passed} passed, ${failed} failed`);
if (findings.length > 0) {
    print(`FINDINGS (${findings.length}):`);
    for (let i = 0; i < findings.length; i++) {
        print(`  ${i + 1}. ${findings[i]}`);
    }
}
print(`========================================`);
if (failed > 0) throw new Error(`torture_1 found ${failed} failures`);

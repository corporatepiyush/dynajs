// timeout: 300
// flags: --test-hooks
// covers: dyna:structures.BloomFilter dyna:structures.CuckooFilter dyna:structures.CountMinSketch dyna:structures.HyperLogLog
// Rule 18 for the sketch API: key sources that throw part way commit nothing (every key converts before any state
// changes), hostile toString/valueOf/getters/Proxies (option keys included), wrong receivers, NUL keys, limit edges
// 0/max/max+1 for sizes and seeds, forged seeded records, forced allocation failure (native memory cap), GC while a
// batch is converting, and a --timeout-ms interrupt inside a key source.
import { sections as __kitSections } from "../lib/kit.js";
import { BloomFilter, CuckooFilter, CountMinSketch, HyperLogLog } from "dyna:structures";
import { CRC32C } from "dyna:hash";
import { Exec, args, setNativeMemoryLimit } from "dyna:sys";
const __kitS = __kitSections("test_structures_ds1b3_adversarial", { chain: true });
const SELF = "tests/structures/test_structures_ds1b3_adversarial.js";
const spin = () => { let i = 0; for (;;) i++; };
if (args().includes("--child")) {
    const which = args()[args().indexOf("--child") + 1];
    const src = ["a", { toString() { spin(); } }];
    const o = which === "bloom" ? new BloomFilter(64) : which === "cms" ? new CountMinSketch(16) : which === "hll" ? new HyperLogLog(4) : new CuckooFilter(8);
    for (;;) { try { o.addMany(src); } catch (e) {} }
}
let n = 0, fails = 0;
const J = (x) => JSON.stringify(x, (k, v) => typeof v === "bigint" ? v + "n" : ArrayBuffer.isView(v) ? Array.from(v) : v);
function eq(a, b, m) { n++; if (J(a) !== J(b)) { fails++; print("FAIL " + m + ": got " + J(a) + ", want " + J(b)); } }
function ok(c, m) { n++; if (!c) { fails++; print("FAIL " + m); } }
function throws(fn, ctor, m) {
    n++;
    try { fn(); } catch (e) { if (!(e instanceof ctor)) { fails++; print("FAIL " + m + ": threw " + e.name + ": " + e.message); } return e; }
    fails++; print("FAIL " + m + ": did not throw");
}
const S = { seed: 3 };
const all = () => [
    ["bloom", new BloomFilter(256, 4, S), (o, s) => o.addMany(s)],
    ["bloom.has", new BloomFilter(256, 4, S), (o, s) => o.mayContainMany(s)],
    ["cuckoo", new CuckooFilter(64, S), (o, s) => o.addMany(s)],
    ["cuckoo.del", new CuckooFilter(64, S), (o, s) => o.deleteMany(s)],
    ["cms", new CountMinSketch(32, 3, S), (o, s) => o.addMany(s)],
    ["cms.counts", new CountMinSketch(32, 3, S), (o, s) => o.addMany(["a", "b"], s)],
    ["cms.count", new CountMinSketch(32, 3, S), (o, s) => o.countMany(s)],
    ["hll", new HyperLogLog(6, S), (o, s) => o.addMany(s)],
];

__kitS.section("a batch that cannot complete commits nothing", () => {
    for (const [name, o, call] of all()) {
        o.addMany(["base1", "base2"]);
        const before = o.clone();
        const same = (m) => ok(o.equals(before), name + " unchanged after " + m);
        function* gen() { yield "g"; throw new EvalError("gen"); }
        const counts = name === "cms.counts";
        if (!counts) {
            throws(() => call(o, gen()), EvalError, name + " generator throw"); same("generator");
            throws(() => call(o, ["x", { toString() { throw new URIError("ts"); } }]), URIError, name + " toString throw"); same("toString");
            throws(() => call(o, ["x", Symbol("s")]), TypeError, name + " symbol key"); same("symbol");
            throws(() => call(o, new Proxy(["x", "y"], { get(t, k) { if (k === "1") throw new RangeError("trap"); return Reflect.get(t, k); } })), RangeError, name + " proxy trap"); same("proxy");
            const g = ["x", "y"]; Object.defineProperty(g, 1, { get() { throw new SyntaxError("getter"); } });
            throws(() => call(o, g), SyntaxError, name + " array getter"); same("getter");
            throws(() => call(o, 5), TypeError, name + " a number is not a source");
            throws(() => call(o, "ab"), TypeError, name + " a string is not a source");
            throws(() => call(o, new Float16Array ? new Float16Array(2) : [Symbol()]), TypeError, name + " Float16Array");
            same("bad sources");
        } else {
            for (const bad of [[1, NaN], [1, -1], [1, Infinity], [1, 2 ** 64], [1], [1, 2, 3], [1, "2"]])
                throws(() => call(o, bad), bad.length === 2 && typeof bad[1] === "number" ? RangeError : Error, name + " counts " + J(bad));
            same("bad counts");
        }
        if (counts) continue;
        const victim = ["k1", "k2"];
        const evil = { toString() { victim.length = 0; o.clear?.(); return "evil"; } };
        const r = call(o, ["first", evil, "last"]);
        ok(r !== undefined, name + " a toString that clears the target runs before any key is applied");
    }
});

__kitS.section("receivers, options, NUL keys, limit edges", () => {
    for (const C of [BloomFilter, CuckooFilter, CountMinSketch, HyperLogLog]) {
        const p = C.prototype;
        for (const m of ["addMany", "clear", "clone", "equals", "copyInto"]) throws(() => p[m].call({}, ["a"]), TypeError, C.name + "." + m + " on a plain object");
        throws(() => Object.getOwnPropertyDescriptor(p, "seed").get.call((C === BloomFilter ? new HyperLogLog(4) : new BloomFilter(64))), TypeError, C.name + ".seed on another class");
        const mk = (o) => C === BloomFilter ? new BloomFilter(64, 2, o) : C === CountMinSketch ? new CountMinSketch(16, 2, o) : C === HyperLogLog ? new HyperLogLog(4, o) : new CuckooFilter(16, o);
        throws(() => mk({ seed: 1, bogus: 2 }), TypeError, C.name + " unknown option key");
        throws(() => mk(5), TypeError, C.name + " non-object options");
        for (const bad of [-1, 1.5, 2 ** 53, NaN, Infinity, 2n ** 64n, -1n]) throws(() => mk({ seed: bad }), RangeError, C.name + " seed " + String(bad));
        for (const bad of ["1", {}, { valueOf: () => 1 }, null, true]) throws(() => mk({ seed: bad }), TypeError, C.name + " seed type " + J(bad));
        throws(() => mk({ get seed() { throw new EvalError("g"); } }), EvalError, C.name + " seed getter throws");
        throws(() => mk(new Proxy({}, { ownKeys() { throw new URIError("ownKeys"); } })), URIError, C.name + " options proxy ownKeys");
        let reads = 0;
        ok(mk(new Proxy({ seed: 9 }, { get(t, k) { reads++; return Reflect.get(t, k); } })).seed === 9n && reads === 1, C.name + " proxy options read once");
        const a = mk({ seed: 1 }), b = mk({ seed: 1 });
        a.addMany(["a\0b"]); b.addMany(["a"]);
        if (C !== HyperLogLog) ok(!a.equals(b), C.name + " a NUL inside a key is part of the key");
        throws(() => a.copyInto(new Float16Array(2)), TypeError, C.name + " copyInto Float16Array");
        throws(() => a.copyInto(new BigInt64Array(2)), TypeError, C.name + " copyInto BigInt64Array");
        throws(() => a.copyInto(new Uint8Array(2), -1), RangeError, C.name + " copyInto negative start");
        const ab = new ArrayBuffer(8), view = new Uint8Array(ab);
        throws(() => a.copyInto(view, { valueOf() { ab.transfer(); return 0; } }), TypeError, C.name + " copyInto dest detached by start");
        eq(a.copyInto(new Uint8Array(0)), 0, C.name + " copyInto an empty dest");
    }
    throws(() => new BloomFilter(0, 1, S), RangeError, "bloom 0 bits");
    eq(new BloomFilter(2 ** 30, 1, S).bits, 2 ** 30, "bloom 2^30 bits");
    throws(() => new BloomFilter(2 ** 30 + 1, 1, S), RangeError, "bloom 2^30+1 bits");
    eq(new CountMinSketch(2 ** 24, 1, S).width, 2 ** 24, "cms 2^24 counters");
    throws(() => new CountMinSketch(2 ** 23 + 1, 2, S), RangeError, "cms 2^24+2 counters");
    throws(() => new CountMinSketch(1, 65, S), RangeError, "cms depth 65");
    eq([new HyperLogLog(4, S).registers, new HyperLogLog(18, S).registers], [16, 262144], "hll precision 4 and 18");
    throws(() => new HyperLogLog(3, S), RangeError, "hll 3"); throws(() => new HyperLogLog(19, S), RangeError, "hll 19");
    eq(new CuckooFilter(1, S).capacity, 4, "cuckoo capacity 1"); eq(new CuckooFilter(2 ** 26, S).capacity, 2 ** 27, "cuckoo 2^26");
    throws(() => new CuckooFilter(0, S), RangeError, "cuckoo 0"); throws(() => new CuckooFilter(2 ** 26 + 1, S), RangeError, "cuckoo 2^26+1");
    throws(() => new CuckooFilter(), RangeError, "cuckoo without capacity");
});

const SEED_REC = (o) => o.serialize();
function reseal(b) { new DataView(b.buffer, b.byteOffset, b.length).setUint32(b.length - 4, CRC32C(b.subarray(0, b.length - 4)) >>> 0, true); return b; }
__kitS.section("forged seeded records", () => {
    const H = 20, dv = (b) => new DataView(b.buffer, b.byteOffset, b.length);
    const bl = SEED_REC(new BloomFilter(128, 3, S));
    const f1 = bl.slice(); f1[H + 12] = 2; throws(() => BloomFilter.deserialize(reseal(f1)), TypeError, "bloom unknown hash kind");
    const f2 = bl.slice(); f2[H + 12] = 0; throws(() => BloomFilter.deserialize(reseal(f2)), TypeError, "bloom legacy hash kind with a seed");
    const f3 = bl.slice(); dv(f3).setUint32(H + 8, 33, true); throws(() => BloomFilter.deserialize(reseal(f3)), TypeError, "bloom 33 hashes");
    const f4 = bl.slice(); f4[H + 21] = 7; throws(() => BloomFilter.deserialize(reseal(f4)), TypeError, "bloom cell kind 7");
    const cm = SEED_REC(new CountMinSketch(8, 2, S));
    const c1 = cm.slice(); dv(c1).setUint32(H + 8, 65, true); throws(() => CountMinSketch.deserialize(reseal(c1)), TypeError, "cms depth 65");
    const c2 = cm.slice(0, cm.length - 6); throws(() => CountMinSketch.deserialize(c2), Error, "cms truncated");
    const hl = SEED_REC(new HyperLogLog(4, S).addMany(["a"]));
    const h1 = hl.slice(); dv(h1).setUint32(H + 4, 19, true); throws(() => HyperLogLog.deserialize(reseal(h1)), TypeError, "hll precision 19");
    const raw = new HyperLogLog(4, { seed: 1 }); const rr = raw.serialize();
    ok(rr[H + 16] === 1, "a fresh hll record uses runs");
    const big = new Uint8Array(H + 17 + 2 + 4); big.set(rr.subarray(0, H + 16)); dv(big).setBigUint64(12, BigInt(17 + 2), true);
    big[H + 16] = 1; big[H + 17] = 16; big[H + 18] = 62; throws(() => HyperLogLog.deserialize(reseal(big)), TypeError, "hll register 62 > 64 - p + 1");
    const cf = SEED_REC(new CuckooFilter(4, S).addMany(["a"]) && new CuckooFilter(4, S));
    const k1 = cf.slice(); dv(k1).setUint32(H + 4, 3, true); throws(() => CuckooFilter.deserialize(reseal(k1)), TypeError, "cuckoo buckets not a power of two");
    const k2 = cf.slice(); dv(k2).setUint32(H + 8, 5, true); throws(() => CuckooFilter.deserialize(reseal(k2)), TypeError, "cuckoo count disagrees with the slots");
    const k3 = cf.slice(); k3[H + 12] = 1; throws(() => CuckooFilter.deserialize(reseal(k3)), TypeError, "cuckoo stash with fingerprint 0");
});

__kitS.section("forced allocation failure leaves the source intact", () => {
    const keep = new BloomFilter(1 << 22, 3, S); keep.addMany(["a", "b"]);
    const keepH = new HyperLogLog(18, S).addMany(["a"]), keepC = new CountMinSketch(1 << 20, 2, S), keepF = new CuckooFilter(1 << 20, S);
    const recs = [keep.serialize(), keepH.serialize(), keepC.serialize(), keepF.serialize()];
    setNativeMemoryLimit(64 << 10);
    let threw = 0;
    try {
        for (const f of [() => new BloomFilter(1 << 24, 3, S), () => keep.clone(), () => new HyperLogLog(18, S), () => keepH.clone(),
            () => new CountMinSketch(1 << 20, 4, S), () => keepC.clone(), () => new CuckooFilter(1 << 22, S), () => keepF.clone(),
            () => BloomFilter.deserialize(recs[0]), () => HyperLogLog.deserialize(recs[1]), () => CountMinSketch.deserialize(recs[2]),
            () => CuckooFilter.deserialize(recs[3]), () => keep.addMany(Array.from({ length: 50000 }, (_, i) => "key-" + i))]) {
            try { f(); } catch (e) { threw++; }
        }
    } finally { setNativeMemoryLimit(0); }
    ok(threw >= 12, "allocations past the cap throw (" + threw + " of 13)");
    ok(keep.mayContain("a") && keep.mayContain("b") && keep.setBits <= 6, "the source filter is intact");
    ok(keepH.count() > 0 && keepC.totalCount === 0 && keepF.size === 0, "the other sources are intact");
});

__kitS.section("GC while a batch is converting", () => {
    for (let round = 0; round < 20; round++) {
        const b = new BloomFilter(512, 3, S), h = new HyperLogLog(6, S);
        const keys = Array.from({ length: 50 }, (_, i) => i === 25 ? { toString() { gc(); return "mid"; } } : "g" + i);
        b.addMany(keys); h.addMany(keys);
        eq([b.mayContain("mid"), b.mayContain("g49"), h.count() > 30], [true, true, true], "keys survive gc mid-batch");
    }
});

__kitS.section("an interrupt inside a key source ends a catch-all loop", () => {
    for (const mode of ["bloom", "cms", "hll", "cuckoo"]) {
        const t0 = Date.now();
        const i = Exec(args()[0], ["--test-hooks", "--timeout-ms", "300", SELF, "--child", mode], { timeoutMs: 20000 });
        eq(i.code !== 0 && !i.timedOut && /interrupt/i.test(i.stderr + i.stdout), true, mode + " child ends: rc " + i.code + " after " + (Date.now() - t0) + " ms");
    }
});

__kitS.end();
if (fails === 0) print("test_structures_ds1b3_adversarial: all " + n + " checks passed");
else throw new Error("test_structures_ds1b3_adversarial: " + fails + " of " + n + " failed");

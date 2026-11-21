// timeout: 300
// flags: --test-hooks
// covers: dyna:structures.TDigest dyna:structures.TopK
// DS1b slice 3b: TDigest and TopK to the DS1a protocol (batch, merge, clone/equals/clear, copyInto, bytes, records, save/load)
// plus the bugs it fixed: B1 weights < 1 snapped every quantile to min; B2/B3/B4 a total or weighted sum that overflowed to
// Infinity gave NaN estimates and a record its own deserialize() rejected (now RangeError, nothing changed); B8 a record
// holding a full centroid list decoded into a digest that silently dropped every later add; B9 max of {-0, 0} was -0.
// GOLD records were written by the binary before this slice and must decode to the same estimates. Rule 18: hostile
// sources (iterables and array-likes) commit nothing, wrong receivers, NUL keys, limit edges, native memory cap, gc mid-batch, interrupt child.
import { sections as __kitSections } from "../lib/kit.js";
import { TDigest, TopK } from "dyna:structures";
import { Exec, args, setNativeMemoryLimit } from "dyna:sys";
import { Path, makeTempDir, removeAll } from "dyna:file";
const __kitS = __kitSections("test_structures_ds1b3b_protocol", { chain: true });
const SELF = "tests/structures/test_structures_ds1b3b_protocol.js";
const spin = () => { let i = 0; for (;;) i++; };
if (args().includes("--child")) {
    const which = args()[args().indexOf("--child") + 1];
    const t = new TDigest(), k = new TopK(4);
    for (;;) {
        try {
            if (which === "td") t.addMany((function* () { yield 1; spin(); })());
            else k.addMany(["a", { toString() { spin(); } }]);
        } catch (e) {}
    }
}
let n = 0, fails = 0;
const J = (x) => JSON.stringify(x, (k, v) => typeof v === "number" && !Number.isFinite(v) ? String(v) : ArrayBuffer.isView(v) ? Array.from(v) : v);
function eq(a, b, m) { n++; if (J(a) !== J(b)) { fails++; print("FAIL " + m + ": got " + J(a) + ", want " + J(b)); } }
function ok(c, m) { n++; if (!c) { fails++; print("FAIL " + m); } }
function throws(fn, ctor, m) {
    n++;
    try { fn(); } catch (e) { if (!(e instanceof ctor)) { fails++; print("FAIL " + m + ": threw " + e.name + ": " + e.message); } return e; }
    fails++; print("FAIL " + m + ": did not throw");
}
const unhex = (h) => Uint8Array.from(h.match(/../g), (x) => parseInt(x, 16));
const GOLD = {"A":{"rec":"44594e530100220000000000080300000000000000000000000024c000000000000034c000000000000034400000000000a05d40000000002e00000000000000000034c0000000000000f03f000000000000314000000000000000400000000000002a40000000000000f03f000000000000224000000000000000400000000000001440000000000000f03f000000000000f03f000000000000004000000000000008c0000000000000f03f0000000000001cc0000000000000004000000000000026c0000000000000f03f0000000000002ec0000000000000004000000000000033c0000000000000f03f000000000000324000000000000000400000000000002c40000000000000f03f000000000000244000000000000000400000000000001840000000000000f03f0000000000000040000000000000004000000000000000c0000000000000f03f00000000000018c0000000000000004000000000000024c0000000000000f03f0000000000002cc0000000000000004000000000000032c0000000000000f03f000000000000334000000000000000400000000000002e40000000000000f03f000000000000264000000000000000400000000000001c40000000000000f03f00000000000008400000000000000040000000000000f0bf000000000000f03f00000000000014c0000000000000004000000000000022c0000000000000f03f0000000000002ac0000000000000004000000000000031c0000000000000f03f000000000000344000000000000000400000000000003040000000000000f03f000000000000284000000000000000400000000000002040000000000000f03f000000000000104000000000000000400000000000000000000000000000f03f00000000000010c0000000000000004000000000000020c0000000000000f03f00000000000028c000000000000000400000000000000000000000000000f03f0000000000000c40000000000000f03f0000000000001c40000000000000f03f0000000000002540000000000000f03f0000000000002c40000000000000f03f0000000000803140000000000000f03fe7a2ef32","q":[-20,-20,-14.769696969696968,-4.648305555555555,2.291190476190476,17.299047619047617,20,20],"cdf":[0.3214550853749072,0.44293716676790174,0.6393901164716976,1],"count":66,"mean":1.7954545454545454,"centroids":6},"B":{"rec":"44594e530100220000000000b80000000000000000000000000024c000000000000000000000000000005040000000000080694000000000090000000000000000000000000000000000f03f000000000000f03f000000000000f03f0000000000001040000000000000f03f0000000000002240000000000000f03f0000000000003040000000000000f03f0000000000003940000000000000f03f0000000000004240000000000000f03f0000000000804840000000000000f03f0000000000005040000000000000f03f74b8f866","q":[0,0,0,7.3500000000000005,17,64,64,64],"cdf":[0,0.05555555555555555,0.3333333333333333,0.6604938271604939],"count":9,"mean":22.666666666666668,"centroids":6},"K":{"rec":"44594e530100230000000000650000000000000004000000040000000000000000002e400100000061000000000000104000000000000000000300000062007800000000000000400000000000000000000000000000000000001040000000000000004001000000640000000000001440000000000000000048f73981","list":[["d",5,0],["",4,2],["a",4,0],["b\u0000x",2,0]],"total":15}};
let seed = 0x2545f491;
const rnd = () => ((seed = (Math.imul(seed ^ (seed >>> 15), 0x2c1b3c6d) + 0x6d2b79f5) >>> 0) / 2 ** 32);
const QS = [0, 0.01, 0.1, 0.33, 0.5, 0.9, 0.99, 1];

__kitS.section("records written before this slice", () => {
    for (const name of ["A", "B"]) {
        const g = GOLD[name], t = TDigest.deserialize(unhex(g.rec));
        eq(QS.map((q) => t.quantile(q)), g.q, "gold " + name + " quantiles");
        eq([-5, 0, 7.5, 30].map((x) => t.cdf(x)), g.cdf, "gold " + name + " cdf");
        eq([t.count, t.mean, t.centroids], [g.count, g.mean, g.centroids], "gold " + name + " count/mean/centroids");
        eq(Array.from(t.serialize()), Array.from(unhex(g.rec)), "gold " + name + " re-serializes to the same bytes");
    }
    const k = TopK.deserialize(unhex(GOLD.K.rec));
    eq([k.list(), k.total], [GOLD.K.list, GOLD.K.total], "gold TopK list and total");
    eq(Array.from(k.serialize()), Array.from(unhex(GOLD.K.rec)), "gold TopK re-serializes to the same bytes");
});

__kitS.section("TDigest protocol", () => {
    const xs = Float64Array.from({ length: 5000 }, () => Math.exp(rnd() * 6) - 1), ws = Float64Array.from(xs, (_, i) => 1 + (i % 4));
    const a = new TDigest(50), b = new TDigest(50);
    for (let i = 0; i < xs.length; i++) a.add(xs[i], ws[i]);
    ok(b.addMany(xs, ws) === b && a.equals(b), "addMany(values, weights) == add loop");
    const c = new TDigest(50); c.addMany(new Set([1, 2, 3])); const d = new TDigest(50); d.add(1); d.add(2); d.add(3);
    ok(c.equals(d), "addMany takes an iterable");
    eq(Array.from(a.quantiles(QS)), QS.map((q) => a.quantile(q)), "quantiles == quantile");
    eq(Array.from(a.cdfs([0, 5, 50, 400])), [0, 5, 50, 400].map((x) => a.cdf(x)), "cdfs == cdf");
    const cl = a.clone(); ok(cl.equals(a) && cl !== a, "clone equals");
    cl.add(7); ok(!cl.equals(a), "a changed clone differs");
    ok(!a.equals(new TopK(3)) && !a.equals(null) && !a.equals({}), "equals is false for other things");
    const m = new TDigest(50).merge(a).merge(new TDigest(10)); eq([m.count, m.min, m.max], [a.count, a.min, a.max], "merge copies count/min/max");
    const self = a.clone(); self.merge(self); eq(self.count, 2 * a.count, "merge with itself doubles the weight");
    const cells = new Float64Array(a.centroids * 2), got = a.copyInto(cells);
    eq(got, a.centroids * 2, "copyInto writes mean, weight cells");
    let sw = 0; for (let i = 1; i < got; i += 2) sw += cells[i]; eq(sw, a.count, "copyInto weights sum to count");
    eq(a.copyInto(new Float64Array(3), got - 1), 1, "copyInto start near the end");
    eq(a.copyInto(new Float64Array(3), got), 0, "copyInto start at the end");
    eq(new TDigest(100).bytes, 96 + 16 * 664, "bytes: struct plus one centroid array");
    ok(a.bytes === 96 + 16 * 364 * 3, "bytes after queries: three arrays (" + a.bytes + ")");
    const cleared = a.clone().clear(); eq([cleared.count, cleared.min, cleared.centroids, Number.isNaN(cleared.quantile(0.5))], [0, undefined, 0, true], "clear empties");
    ok(TDigest.deserialize(a.serialize()).equals(a), "record round trip equals");
});

__kitS.section("TDigest bugs B1 B2 B3 B8 B9", () => {
    const t = new TDigest(10); for (let i = 0; i < 1000; i++) t.add(i, 0.001);
    ok(Math.abs(t.quantile(0.5) - 499.5) < 25 && Math.abs(t.quantile(0.9) - 899.5) < 25, "B1 weights 0.001 estimate like unit weights: " + t.quantile(0.5));
    const u = new TDigest(); u.add(1, 8e307); const before = u.clone();
    throws(() => u.add(2, 8e307), RangeError, "B2 total overflow"); ok(u.equals(before), "B2 nothing changed");
    throws(() => u.add(1e300, 1e10), RangeError, "B3 weighted sum overflow"); ok(u.equals(before), "B3 nothing changed");
    throws(() => u.addMany([1, 2], [1, 8e307]), RangeError, "B2 addMany overflow"); ok(u.equals(before), "addMany all or nothing");
    throws(() => u.merge(before), RangeError, "merge overflow"); ok(u.equals(before), "merge refused leaves it");
    ok(TDigest.deserialize(u.serialize()).equals(u), "a digest near the limit still round trips");
    const z = new TDigest(); z.add(-0); z.add(0); ok(Object.is(z.min, -0) && Object.is(z.max, 0), "B9 min -0, max +0");
    const cap = 124, body = new Uint8Array(36 + 16 * cap), dv = new DataView(body.buffer);
    dv.setFloat64(0, 10, true); dv.setFloat64(16, cap - 1, true); dv.setFloat64(24, cap * (cap - 1) / 2, true); dv.setUint32(32, cap, true);
    for (let i = 0; i < cap; i++) { dv.setFloat64(36 + 16 * i, i, true); dv.setFloat64(44 + 16 * i, 1, true); }
    const ref = new TDigest(10).serialize(), rec = new Uint8Array(20 + body.length + 4);
    rec.set(ref.subarray(0, 20)); rec.set(body, 20); new DataView(rec.buffer).setBigUint64(12, BigInt(body.length), true);
    const full = TDigest.deserialize(reseal(rec)); full.add(5000);
    eq([full.count, full.max], [cap + 1, 5000], "B8 a full decoded digest still takes values");
});
import { CRC32C } from "dyna:hash";
function reseal(b) { new DataView(b.buffer, b.byteOffset, b.length).setUint32(b.length - 4, CRC32C(b.subarray(0, b.length - 4)) >>> 0, true); return b; }

__kitS.section("TopK protocol and merge guarantees", () => {
    const N = 30000, K = 32, keys = Array.from({ length: N }, () => "k" + Math.floor(rnd() ** 4 * 2000)), cs = keys.map((_, i) => 1 + (i % 3));
    const a = new TopK(K), b = new TopK(K), ex = new Map();
    keys.forEach((k, i) => { a.add(k, cs[i]); ex.set(k, (ex.get(k) ?? 0) + cs[i]); });
    ok(b.addMany(keys, cs) === b && a.equals(b), "addMany(keys, counts) == add loop (different seeds)");
    const probe = ["k0", "k1", "k3", "nope", "k1999"];
    eq(Array.from(a.countMany(probe)), probe.map((k) => a.count(k)), "countMany == count");
    eq(Array.from(a.hasMany(probe)), probe.map((k) => a.has(k) ? 1 : 0), "hasMany == has");
    eq(Array.from(new TopK(3).addMany(new Uint16Array([7, 7, 9])).list()), [["7", 2, 0], ["9", 1, 0]], "integer typed keys are decimal strings");
    const half = new TopK(K), rest = new TopK(K), exm = new Map();
    keys.forEach((k, i) => { (i % 3 ? half : rest).add(k, 1); exm.set(k, (exm.get(k) ?? 0) + 1); });
    half.merge(rest);
    let bad = 0, missed = 0; const floor = half.size === K ? Math.min(...half.list().map((r) => r[1])) : 0;
    for (const [k, v] of exm) {
        if (half.has(k)) { if (!(half.count(k) - half.error(k) <= v && v <= half.count(k))) bad++; }
        else { if (v > floor) bad++; if (v * K > N) missed++; }
    }
    eq([bad, missed, half.total, half.size], [0, 0, N, K], "merged: count - error <= true <= count, heavy hitters listed");
    throws(() => half.merge(half), TypeError, "merge itself"); throws(() => half.merge(new TopK(K + 1)), TypeError, "merge unequal k");
    throws(() => half.merge(new TDigest()), TypeError, "merge another class");
    const cl = a.clone(); ok(cl.equals(a), "clone equals"); cl.add("zz", 1e6); ok(!cl.equals(a), "changed clone differs");
    const dest = new Float64Array(K + 2); eq(a.copyInto(dest), K, "copyInto writes size counts");
    eq(Array.from(dest.subarray(0, K)), a.list().map((r) => r[1]), "copyInto in list() order");
    eq(a.copyInto(dest, K), 0, "copyInto start at size");
    const small = new TopK(2); small.add("ab"); small.add("c\0d"); eq(small.bytes, 56 + 36 * 2 + 32 * 16 + 3 + 4, "bytes formula");
    eq([small.clear().size, small.total, small.has("ab")], [0, 0, false], "clear");
    ok(TopK.deserialize(a.serialize()).equals(a), "record round trip");
});

__kitS.section("TopK bug B4 and limits", () => {
    const k = new TopK(2); k.add("a", 1e308); const before = k.clone();
    throws(() => k.add("a", 1e308), RangeError, "B4 total overflow"); ok(k.equals(before), "B4 nothing changed");
    throws(() => k.addMany(["x", "y"], [1, 1e308]), RangeError, "B4 addMany overflow"); ok(k.equals(before), "addMany all or nothing");
    ok(TopK.deserialize(k.serialize()).equals(k), "round trip near the limit");
    for (const bad of [0, -1, NaN, Infinity, -0]) throws(() => k.add("q", bad), RangeError, "count " + bad);
    throws(() => k.addMany(["x", "y"], [1, 0]), RangeError, "addMany count 0"); throws(() => k.addMany(["x", "y"], [1]), RangeError, "addMany counts length");
    ok(k.equals(before), "bad counts commit nothing");
    throws(() => new TopK(0), RangeError, "k 0"); throws(() => new TopK(2 ** 20 + 1), RangeError, "k 2^20+1"); eq(new TopK(2 ** 20).k, 2 ** 20, "k 2^20");
    eq(new TopK(1).k, 1, "k 1");
    const t = new TopK(3); t.add("a\0b", 2); t.add("a", 1); t.add("", 5);
    eq(t.list(), [["", 5, 0], ["a\0b", 2, 0], ["a", 1, 0]], "NUL and empty keys are distinct keys");
    throws(() => new TDigest(9.99), RangeError, "compression 9.99"); throws(() => new TDigest(10000.5), RangeError, "compression 10000.5");
    throws(() => new TDigest(NaN), RangeError, "compression NaN"); eq([new TDigest(10).compression, new TDigest(10000).compression], [10, 10000], "compression 10 and 10000");
    const d = new TDigest();
    for (const w of [0, -0, -1, NaN, Infinity]) throws(() => d.add(1, w), RangeError, "weight " + w);
    for (const x of [NaN, Infinity, -Infinity]) throws(() => d.add(x), RangeError, "value " + x);
    d.add(Number.MAX_VALUE); d.add(-Number.MAX_VALUE); eq([d.min, d.max], [-Number.MAX_VALUE, Number.MAX_VALUE], "MAX_VALUE values");
    throws(() => d.quantiles([0.5, 1.5]), RangeError, "quantiles out of range"); throws(() => d.cdfs([1, NaN]), TypeError, "cdfs NaN");
});

__kitS.section("hostile sources commit nothing", () => {
    const td = new TDigest(20); td.addMany([1, 2, 3]);
    const tk = new TopK(4); tk.addMany(["a", "b"]);
    const calls = [
        ["td.addMany", td, (s) => td.addMany(s)], ["td.addMany weights", td, (s) => td.addMany([1, 2], s)],
        ["tk.addMany", tk, (s) => tk.addMany(s)], ["tk.addMany counts", tk, (s) => tk.addMany(["x", "y"], s)],
        ["tk.countMany", tk, (s) => tk.countMany(s)], ["tk.hasMany", tk, (s) => tk.hasMany(s)],
        ["td.quantiles", td, (s) => td.quantiles(s)], ["td.cdfs", td, (s) => td.cdfs(s)],
    ];
    for (const [name, o, call] of calls) {
        const before = o.clone();
        function* gen() { yield 1; throw new EvalError("gen"); }
        throws(() => call(gen()), EvalError, name + " generator throw");
        const numeric = !/tk\.(addMany|countMany|hasMany)$/.test(name);
        throws(() => call([1, { valueOf() { throw new URIError("v"); }, toString() { throw new URIError("ts"); } }]), numeric ? TypeError : URIError, name + (numeric ? " an object is not a number (no valueOf runs)" : " toString throw"));
        throws(() => call(new Proxy([1, 2], { get(t, k) { if (k === "1") throw new RangeError("trap"); return Reflect.get(t, k); } })), RangeError, name + " proxy trap");
        const g = [1, 2]; Object.defineProperty(g, 1, { get() { throw new SyntaxError("getter"); } });
        throws(() => call(g), SyntaxError, name + " array getter");
        throws(() => call(5), TypeError, name + " a number is not a source");
        ok(o.equals(before), name + " unchanged");
    }
    td.addMany((function* () { yield 4; td.clear(); yield 9; })()); eq([td.count, td.max], [2, 9], "a generator that clears the digest runs before any value is added");
    const evk = { toString() { tk.clear(); return "z"; } };
    tk.addMany(["q", evk]); eq(tk.list(), [["q", 1, 0], ["z", 1, 0]], "a toString that clears the summary runs before any key is added");
    for (const C of [TDigest, TopK]) {
        const p = C.prototype;
        for (const m of ["addMany", "clear", "clone", "equals", "copyInto", "merge"]) throws(() => p[m].call({}, [1]), TypeError, C.name + "." + m + " on a plain object");
        throws(() => Object.getOwnPropertyDescriptor(p, "bytes").get.call(C === TDigest ? new TopK(2) : new TDigest()), TypeError, C.name + ".bytes on another class");
        const o = C === TDigest ? new TDigest().addMany([1, 2]) : new TopK(2).addMany(["a"]);
        throws(() => o.copyInto(new BigInt64Array(2)), TypeError, C.name + " copyInto BigInt64Array");
        throws(() => o.copyInto(new Uint8Array(2), -1), RangeError, C.name + " copyInto negative start");
        const ab = new ArrayBuffer(16), view = new Float64Array(ab);
        throws(() => o.copyInto(view, { valueOf() { ab.transfer(); return 0; } }), TypeError, C.name + " copyInto dest detached by start");
    }
});

__kitS.section("save and load", () => {
    const dir = makeTempDir("ds1b3b");
    try {
        const t = new TDigest(30); for (let i = 0; i < 500; i++) t.add(Math.sin(i) * 100, 1 + (i & 1));
        const k = new TopK(8); for (let i = 0; i < 500; i++) k.add("k" + (i * i % 37), 1 + (i % 4));
        for (const [name, o] of [["td", t], ["tk", k]]) {
            const p = new Path(dir + "/" + name + ".dyn");
            o.save(p);
            for (const opts of [undefined, { mmap: true }]) {
                const l = o.constructor.load(p, opts);
                ok(l.equals(o), name + " load " + J(opts) + " equals");
            }
            const l = o.constructor.load(p); if (name === "td") l.add(1); else l.add("x"); l.save(p);
            ok(o.constructor.load(p).equals(l), name + " mutated, saved again, reloads equal");
        }
    } finally { removeAll(dir); }
});

__kitS.section("forced allocation failure leaves the sources intact", () => {
    const keepT = new TDigest(10000); keepT.addMany(Float64Array.from({ length: 1000 }, (_, i) => i));
    const keepK = new TopK(4096); keepK.addMany(Array.from({ length: 3000 }, (_, i) => "key" + i));
    const recT = keepT.serialize(), recK = keepK.serialize(), sT = keepT.clone(), sK = keepK.clone();
    setNativeMemoryLimit(64 << 10);
    let threw = 0;
    try {
        for (const f of [() => new TDigest(10000), () => keepT.clone(), () => TDigest.deserialize(recT), () => new TopK(2 ** 20),
            () => keepK.clone(), () => TopK.deserialize(recK), () => keepK.merge(sK), () => keepK.list(),
            () => keepK.addMany(Array.from({ length: 5000 }, (_, i) => "new-" + i))]) {
            try { f(); } catch (e) { threw++; }
        }
    } finally { setNativeMemoryLimit(0); }
    ok(threw >= 7, "allocations past the cap throw (" + threw + " of 9)");
    ok(keepT.equals(sT), "the digest is intact");
    ok(keepK.size >= sK.size && keepK.total >= sK.total && TopK.deserialize(keepK.serialize()).equals(keepK), "the summary stays consistent (" + keepK.size + " counters)");
});

__kitS.section("GC while a batch is converting", () => {
    for (let round = 0; round < 20; round++) {
        const t = new TDigest(20), k = new TopK(8);
        t.addMany((function* () { for (let i = 0; i < 50; i++) { if (i === 25) gc(); yield i === 25 ? 1000 : i; } })());
        k.addMany(Array.from({ length: 50 }, (_, i) => i === 25 ? { toString() { gc(); return "mid"; } } : "g" + (i % 5)));
        eq([t.count, t.max, k.has("mid"), k.total], [50, 1000, true, 50], "values survive gc mid-batch");
    }
});

__kitS.section("array-like sources (StructureSource = Iterable | ArrayLike)", () => {
    const t = new TDigest();
    t.addMany({ length: 3, 0: 1, 1: 2, 2: 3 }, { length: 3, 0: 1, 1: 1, 2: 2 });
    eq([t.count, t.min, t.max], [4, 1, 3], "td addMany takes array-like values and weights");
    eq(Array.from(t.quantiles({ length: 2, 0: 0, 1: 1 })), [1, 3], "td quantiles takes an array-like");
    eq(Array.from(t.cdfs({ length: 1, 0: 0 })), [0], "td cdfs takes an array-like");
    eq(t.addMany({ length: 0 }).count, 4, "empty array-like adds nothing");
    eq(t.addMany({}).count, 4, "an object without length or Symbol.iterator is an empty array-like");
    eq(new TopK(4).addMany({ size: 2 }).total, 0, "an options-like object reads as length 0");
    throws(() => t.addMany({ [Symbol.iterator]: 1, length: 1, 0: 5 }), TypeError, "a non-callable Symbol.iterator is a TypeError, not an array-like");
    eq(t.addMany({ [Symbol.iterator]: undefined, length: 1, 0: 2 }).count, 5, "an undefined Symbol.iterator falls back to array-like");
    throws(() => t.addMany(new Proxy({ length: 1, 0: 1 }, { get(o, p) { if (p === "length") throw new RangeError("len trap"); return o[p]; } })), RangeError, "a throwing length get trap propagates");
    const k = new TopK(4);
    k.addMany({ length: 2, 0: "a", 1: "b" }, { length: 2, 0: 2, 1: 1 });
    eq(k.list(), [["a", 2, 0], ["b", 1, 0]], "tk addMany takes array-like keys and counts");
    eq(Array.from(k.countMany({ length: 2, 0: "a", 1: "zz" })), [2, 0], "tk countMany takes an array-like");
    eq(Array.from(k.hasMany({ length: 1, 0: "b" })), [1], "tk hasMany takes an array-like");
    const before = t.clone(), kb = k.clone();
    throws(() => t.addMany({ get length() { throw new RangeError("len"); } }), RangeError, "a throwing length getter propagates");
    throws(() => t.addMany({ length: 2, 0: 5, get 1() { throw new SyntaxError("el"); } }), SyntaxError, "a throwing element getter propagates");
    throws(() => t.addMany({ length: 2 ** 40 }), RangeError, "an array-like longer than the item limit");
    throws(() => t.addMany({ length: { valueOf() { throw new EvalError("vo"); } } }), EvalError, "a throwing length valueOf propagates");
    throws(() => k.addMany({ length: 2, 0: "q", 1: { toString() { throw new URIError("ts"); } } }), URIError, "a throwing key toString propagates");
    throws(() => k.addMany(new Proxy({ length: 1, 0: "p" }, { get(o, p) { if (p === "0") throw new TypeError("proxy"); return o[p]; } })), TypeError, "a Proxy trap error propagates");
    ok(t.equals(before) && k.equals(kb), "failed array-like sources commit nothing");
    t.addMany(new Proxy({ length: 2, 0: 7, 1: 8 }, {}));
    eq(t.max, 8, "a Proxy array-like is read through its traps");
    eq(t.addMany({ length: -5 }).count, before.count + 2, "a negative length reads as 0");
    eq(t.addMany({ length: "2", 0: 9, 1: 9 }).count, before.count + 4, "length goes through ToLength");
});

__kitS.section("an interrupt inside a source ends a catch-all loop", () => {
    for (const mode of ["td", "tk"]) {
        const t0 = Date.now();
        const i = Exec(args()[0], ["--test-hooks", "--timeout-ms", "300", SELF, "--child", mode], { timeoutMs: 20000 });
        eq(i.code !== 0 && !i.timedOut && /interrupt/i.test(i.stderr + i.stdout), true, mode + " child ends: rc " + i.code + " after " + (Date.now() - t0) + " ms");
    }
});

__kitS.end();
if (fails === 0) print("test_structures_ds1b3b_protocol: all " + n + " checks passed");
else throw new Error("test_structures_ds1b3b_protocol: " + fails + " of " + n + " failed");

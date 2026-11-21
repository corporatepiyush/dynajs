// covers: dyna:structures.BitSet dyna:structures.RoaringBitmap
// DS1b slice 2: every batch/protocol method of BitSet and RoaringBitmap against a JS Set reference model over seeded
// random op streams (the JS loop each batch call replaces is the model), with the BitSet count cache on and off.
import { sections as __kitSections } from "../lib/kit.js";
import { BitSet, RoaringBitmap } from "dyna:structures";
const __kitS = __kitSections("test_structures_ds1b2_model");

let n = 0, fails = 0;
const show = (v) => ArrayBuffer.isView(v) ? "[" + Array.from(v).slice(0, 20) + (v.length > 20 ? ",..." : "") + "]" : Array.isArray(v) ? "[" + v.slice(0, 20).map(show) + "]" : String(v);
function same(a, b) {
    if ((Array.isArray(a) || ArrayBuffer.isView(a)) && (Array.isArray(b) || ArrayBuffer.isView(b)))
        return a.length === b.length && Array.prototype.every.call(a, (x, i) => same(x, b[i]));
    return Object.is(a, b);
}
function eq(a, b, m) { n++; if (!same(a, b)) { fails++; if (fails < 30) print("FAIL " + m + ": got " + show(a) + ", want " + show(b)); } }
function rng(seed) {
    let a = seed >>> 0;
    const next = () => {
        a = (a + 0x6D2B79F5) | 0;
        let t = Math.imul(a ^ (a >>> 15), 1 | a);
        t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
        return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
    };
    next.below = (k) => Math.floor(next() * k);
    return next;
}
const shapes = [(a) => a, (a) => Uint32Array.from(a), (a) => new Float64Array(a), (a) => (function* () { yield* a; })(), (a) => new Set(a)];
const qshapes = shapes.slice(0, 4);
const sorted = (s) => Array.from(s).sort((x, y) => x - y);

__kitS.section("BitSet ops vs a Set model, cache off and on", () => {
    for (const cache of [false, true]) {
        const R = rng(cache ? 7 : 3), b = new BitSet(0, { cache }), m = new Set();
        const pick = () => R() < 0.3 ? R.below(200) : R.below(90000);
        for (let step = 0; step < 300; step++) {
            const op = R.below(10), k = R.below(200), xs = Array.from({ length: k }, pick), shape = shapes[R.below(shapes.length)];
            if (op === 0) { b.setMany(shape(xs)); xs.forEach((x) => m.add(x)); }
            else if (op === 1) { b.clearMany(shape(xs)); xs.forEach((x) => m.delete(x)); }
            else if (op === 2) eq(b.getMany(qshapes[R.below(4)](xs)), Uint8Array.from(xs, (x) => +m.has(x)), "getMany");
            else if (op === 3) { const x = pick(); b.flip(x); m.has(x) ? m.delete(x) : m.add(x); }
            else if (op === 4) {
                const o = BitSet.from(xs), which = R.below(3);
                b[["and", "or", "xor"][which]](o);
                const om = new Set(xs), all = new Set([...m, ...om]);
                for (const x of all) {
                    const v = which === 0 ? m.has(x) && om.has(x) : which === 1 ? m.has(x) || om.has(x) : m.has(x) !== om.has(x);
                    v ? m.add(x) : m.delete(x);
                }
            } else if (op === 5) {
                const want = sorted(m), start = R.below(want.length + 2), dest = new Float64Array(R.below(50));
                const got = b.copyInto(dest, start), exp = want.slice(start, start + dest.length);
                eq([got, Array.from(dest.subarray(0, got))], [exp.length, exp], "copyInto");
            } else if (op === 6) {
                const c = b.clone();
                eq([c.equals(b), b.equals(c), c.count], [true, true, m.size], "clone/equals");
                c.shrinkToFit();
                eq([c.equals(b), c.bytes <= b.bytes, c.toArray()], [true, true, sorted(m)], "shrinkToFit keeps bits");
                const back = BitSet.deserialize(b.serialize());
                eq([back.equals(b), back.count], [true, m.size], "serialize round trip");
            } else if (op === 7) {
                const want = sorted(m);
                eq([...b], want, "iterator");
                eq([...b.values()], want, "values");
                eq([...b.keys()], want, "keys = values");
                eq([...b.rvalues()], want.slice().reverse(), "rvalues");
                eq([...b.rkeys()], want.slice().reverse(), "rkeys");
                eq([...b.entries()].map((e) => e[0] === e[1] ? e[0] : -1), want, "entries [v, v]");
                eq([...b.rentries()].map((e) => e[1]), want.slice().reverse(), "rentries");
            } else if (op === 8 && R() < 0.1) { b.clearAll(); m.clear(); }
            else if (op === 9) { const x = pick(); eq(b.nextSet(x), sorted(m).find((v) => v >= x) ?? -1, "nextSet"); }
            eq([b.count, b.size], [m.size, m.size], "count/size cache=" + cache + " op " + op);
        }
        eq(b.toArray(), sorted(m), "final toArray cache=" + cache);
    }
});

__kitS.section("BitSet.from, equals across capacities, bytes", () => {
    for (const shape of shapes) eq(BitSet.from(shape([5, 1, 64, 5])).toArray(), [1, 5, 64], "from shape");
    const a = new BitSet(1 << 20).set(3), b = BitSet.from([3]);
    eq([a.equals(b), b.equals(a), a.equals(null), a.equals({}), a.equals(new RoaringBitmap([3]))], [true, true, false, false, false], "equals");
    eq([new BitSet().bytes, BitSet.from([0]).bytes, new BitSet(64 * 8).bytes], [16, 16 + 32, 16 + 64], "bytes");
    eq(a.shrinkToFit().bytes, 24, "shrinkToFit trims to one word");
    const c = new BitSet(1 << 20);
    eq(c.serialize().length < 64, true, "an empty set with a big capacity serializes small");
    eq(BitSet.deserialize(c.serialize()).count, 0, "and loads");
});

__kitS.section("RoaringBitmap ops vs a Set model across container kinds", () => {
    const R = rng(11), x = new RoaringBitmap(), m = new Set();
    const pick = () => { const key = R.below(4) * 65536; const r = R(); return key + (r < 0.4 ? R.below(64) : r < 0.5 ? 65472 + R.below(64) : R.below(65536)); };
    const run = () => { const base = pick(), len = R.below(9000); return Array.from({ length: len }, (_, i) => (base + i) % 262144); };
    for (let step = 0; step < 220; step++) {
        const op = R.below(11), xs = R() < 0.3 ? run() : Array.from({ length: R.below(300) }, pick), shape = shapes[R.below(shapes.length)];
        if (op === 0) { x.addMany(shape(xs)); xs.forEach((v) => m.add(v)); }
        else if (op === 1) { let want = 0; for (const v of new Set(xs)) if (m.delete(v)) want++; eq(x.removeMany(shape(xs)), want, "removeMany count"); }
        else if (op === 2) eq(x.hasMany(qshapes[R.below(4)](xs)), Uint8Array.from(xs, (v) => +m.has(v)), "hasMany");
        else if (op === 3) {
            const lo = pick(), hi = Math.min(262144, lo + R.below(140000)), add = R() < 0.5;
            add ? x.addRange(lo, hi) : x.removeRange(lo, hi);
            for (let v = lo; v < hi; v++) add ? m.add(v) : m.delete(v);
        } else if (op === 4) {
            const o = new RoaringBitmap(xs), which = R.below(4), om = new Set(xs);
            const want = new Set([...m, ...om].filter((v) => [m.has(v) && om.has(v), m.has(v) || om.has(v), m.has(v) !== om.has(v), m.has(v) && !om.has(v)][which]));
            eq(x[["andCardinality", "orCardinality", "xorCardinality", "andNotCardinality"][which]](o), want.size, "op cardinality");
            x[["and", "or", "xor", "andNot"][which]](o);
            m.clear(); want.forEach((v) => m.add(v));
        } else if (op === 5) {
            const want = sorted(m), start = R.below(want.length + 2), dest = new Uint32Array(R.below(70));
            const got = x.copyInto(dest, start), exp = want.slice(start, start + dest.length);
            eq([got, Array.from(dest.subarray(0, got))], [exp.length, exp], "copyInto");
        } else if (op === 6) {
            const c = x.clone(), b0 = c.bytes;
            eq([c.equals(x), c.shrinkToFit().equals(x), c.bytes <= b0], [true, true, true], "clone/shrink/equals");
            eq(RoaringBitmap.deserialize(x.serialize()).equals(x), true, "round trip");
        } else if (op === 7) {
            const want = sorted(m);
            eq([...x], want, "iterator"); eq([...x.keys()], want, "keys");
            eq([...x.rvalues()], want.slice().reverse(), "rvalues");
            eq([...x.entries()].every((e) => e[0] === e[1]) && x.entries().next().value?.[0] === want[0], true, "entries [v, v]");
            eq(x.toArray(), Uint32Array.from(want), "toArray");
        } else if (op === 8) { const v = pick(); eq(x.tryAdd(v), !m.has(v), "tryAdd"); m.add(v); }
        else if (op === 9 && R() < 0.1) { x.clear(); m.clear(); }
        else if (op === 10) { const v = pick(); eq(x.delete(v), m.delete(v), "delete"); }
        eq(x.size, m.size, "size after op " + op);
    }
    eq(x.toArray(), Uint32Array.from(sorted(m)), "final");
    eq(RoaringBitmap.from([3, 1, 2, 3]).toArray(), Uint32Array.of(1, 2, 3), "from dedupes and sorts");
    eq([new RoaringBitmap().bytes, x.equals(null), x.equals(new BitSet())], [16, false, false], "bytes of an empty bitmap, equals across classes");
    const big = new RoaringBitmap(); big.addRange(0, 1 << 20);
    eq([big.size, big.bytes < 1000], [1 << 20, true], "full containers hold no data");
});

__kitS.end();
if (fails === 0) print("test_structures_ds1b2_model: all " + n + " checks passed");
else throw new Error("test_structures_ds1b2_model: " + fails + " of " + n + " failed");

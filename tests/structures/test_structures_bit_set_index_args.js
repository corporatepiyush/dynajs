// timeout: 60
// covers: dyna:structures.BitSet dyna:structures.RoaringBitmap
// Single-index argument checks: BitSet set/flip/clear/get/nextSet refuse NaN, undefined, negative, fractional and
// > 2^32-1 indices with RangeError "index out of range" (set/flip also >= 2^30: "bit index too large"); get/clear keep
// accepting any integer past the size. RoaringBitmap select refuses NaN/negative/fractional positions, past the end is
// undefined. ToNumber runs once, before the receiver is read, through valueOf/Symbol.toPrimitive/Proxy traps.
import { sections as __kitSections } from "../lib/kit.js";
import { BitSet, RoaringBitmap } from "dyna:structures";
const __kitS = __kitSections("test_structures_bit_set_index_args", { chain: true });

let n = 0, fails = 0;
const J = (x) => JSON.stringify(x);
function eq(a, b, m) { n++; if (J(a) !== J(b)) { fails++; print("FAIL " + m + ": got " + J(a) + ", want " + J(b)); } }
function throws(fn, ctor, m, re) {
    n++;
    try { fn(); } catch (e) {
        if (!(e instanceof ctor) || (re && !re.test(e.message))) { fails++; print("FAIL " + m + ": threw " + e.name + ": " + e.message); }
        return e;
    }
    fails++; print("FAIL " + m + ": did not throw");
}
const BAD = [undefined, NaN, -1, -0.5, 1.5, 2 ** 32, 2 ** 53, Infinity, -Infinity, "x", {}, [1, 2], 1n];
const OOR = /^index out of range$/;

__kitS.section("every BitSet single-index method refuses what set() refuses", () => {
    for (const m of ["set", "flip", "clear", "get", "nextSet"]) {
        for (const v of BAD) {
            const b = BitSet.from([1, 2, 3]);
            throws(() => b[m](v), v === 1n ? TypeError : RangeError, "BitSet." + m + "(" + String(v) + ")", v === 1n ? null : OOR);
            eq(b.toArray(), [1, 2, 3], "BitSet." + m + "(" + String(v) + ") changed nothing");
        }
        throws(() => new BitSet()[m](), RangeError, "BitSet." + m + "() with no argument", OOR);
    }
    const b = new BitSet();
    for (const m of ["set", "flip"]) {
        throws(() => b[m](2 ** 30), RangeError, m + "(2^30)", /bit index too large/);
        throws(() => b[m](2 ** 32 - 1), RangeError, m + "(2^32-1)", /bit index too large/);
    }
    eq([b.set(2 ** 30 - 1).get(2 ** 30 - 1), b.get(2 ** 32 - 1), b.get(2 ** 31)], [true, false, false], "get past the size is false up to 2^32-1");
    eq([b.clear(2 ** 32 - 1) === b, b.clear(2 ** 31).count, b.nextSet(2 ** 32 - 1), b.nextSet(2 ** 30)], [true, 1, -1, -1], "clear/nextSet past the size");
    eq([b.get(-0), b.set(-0).get(0), b.get("0"), b.nextSet("1"), b.get(true), b.get(null)], [false, true, true, 2 ** 30 - 1, false, true], "-0, numeric strings, booleans and null convert");
});

__kitS.section("hostile conversions run once, before the receiver", () => {
    const b = BitSet.from([5]);
    let calls = 0;
    eq(b.get({ valueOf() { calls++; b.clearAll(); return 5; } }), false, "valueOf may clear the set first");
    eq(calls, 1, "valueOf ran once");
    eq(b.set({ [Symbol.toPrimitive]() { return 7; } }).toArray(), [7], "Symbol.toPrimitive");
    class Boom extends Error {}
    for (const m of ["set", "flip", "clear", "get", "nextSet"]) {
        throws(() => b[m]({ valueOf() { throw new Boom(); } }), Boom, m + " valueOf error propagates");
        throws(() => BitSet.prototype[m].call({}, { valueOf() { throw new Boom(); } }), Boom, m + " converts before checking the receiver");
        throws(() => BitSet.prototype[m].call(new RoaringBitmap(), 1), TypeError, m + " on a RoaringBitmap is a TypeError");
        throws(() => b[m](new Proxy({}, { get(t, k) { if (k === Symbol.toPrimitive) throw new Boom(); } })), Boom, m + " Proxy trap error propagates");
        throws(() => b[m]({ valueOf() { return NaN; } }), RangeError, m + " valueOf NaN is a RangeError", OOR);
    }
});

__kitS.section("RoaringBitmap single-index methods", () => {
    const r = RoaringBitmap.from([3, 70000, 2 ** 32 - 1]);
    for (const v of [NaN, undefined, -1, 0.5, -Infinity, "y"])
        throws(() => r.select(v), RangeError, "select(" + String(v) + ")", /non-negative integer/);
    eq([r.select(0), r.select(2), r.select(3), r.select(2 ** 32), r.select(Infinity), r.select(-0), r.select("1")], [3, 2 ** 32 - 1, undefined, undefined, undefined, 3, 70000], "select in range, past the end and conversions");
    for (const m of ["add", "tryAdd", "delete", "has", "rank"])
        for (const v of [NaN, undefined, -1, 0.5, 2 ** 32])
            throws(() => r[m](v), RangeError, m + "(" + String(v) + ")", /0\.\.2\^32-1/);
    eq(r.toArray(), Uint32Array.from([3, 70000, 2 ** 32 - 1]), "nothing changed");
});

__kitS.end();
if (fails === 0) print("test_structures_bit_set_index_args: all " + n + " checks passed");
else throw new Error("test_structures_bit_set_index_args: " + fails + " of " + n + " failed");

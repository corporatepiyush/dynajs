// covers: integration c:src/builtins/builtin-number.c -- conformance ECMAScript number built-ins: hostile receivers, ar
import { suite } from "../lib/kit.js";
import { makeRng } from "../lib/parametric.js";

// the reference: every double is an integer number of 2^-1074
function sumCases() {
    const rng = makeRng(0x5a11);
    const pick = (list) => list[rng.int(list.length)];
    // Math.sumPrecise: exact sum of the doubles in BigInt units of 2^-1074, rounded once by Number()
    function exact(x) {
        const d = new DataView(new ArrayBuffer(8)); d.setFloat64(0, x);
        const bits = d.getBigUint64(0), exp = Number((bits >> 52n) & 0x7ffn), frac = bits & ((1n << 52n) - 1n);
        const mag = exp ? (frac | (1n << 52n)) << BigInt(exp - 1) : frac;
        return bits >> 63n ? -mag : mag;
    }
    function rounded(units) {
        const neg = units < 0n; let m = neg ? -units : units, e = -1074;
        const extra = m.toString(2).length - 53;
        if (extra > 0) {
            const half = 1n << BigInt(extra - 1), rest = m & ((1n << BigInt(extra)) - 1n);
            m >>= BigInt(extra); e += extra;
            if (rest > half || (rest === half && m & 1n)) m += 1n;
        }
        let v = Number(m);
        for (; e < -1000; e += 74) v *= 2 ** -74;
        v *= 2 ** e;
        return neg ? -v : v;
    }
    const POOL = [1e308, -1e308, 1, 1e-16, 0.1, -0, 0, Infinity, -Infinity, NaN, 3, 2 ** 53, -1, 5e-324, 1.7976931348623157e308, 2 ** -1022, 1e16, -1e16, 0.5];
    const sums = [];
    for (let i = 0; i < 3000; i++) {
        const xs = Array.from({ length: rng.int(10) }, () => (rng.int(3) ? pick(POOL) : (rng.int(2) ? 1 : -1) * (rng.int(1e9) + 1) * 2 ** (rng.int(1900) - 970)));
        let want;
        if (xs.some(Number.isNaN) || (xs.includes(Infinity) && xs.includes(-Infinity))) want = NaN;
        else if (xs.includes(Infinity)) want = Infinity;
        else if (xs.includes(-Infinity)) want = -Infinity;
        else if (xs.every((x) => Object.is(x, -0))) want = -0;
        else want = rounded(xs.reduce((a, x) => a + exact(x), 0n));
        sums.push([xs.map((x) => (Object.is(x, -0) ? "-0" : String(x))), Object.is(want, -0) ? "-0" : String(want)]);
    }
    return sums;
}

const t = suite("es-number-worst-case-extra");
t.test("Math.sumPrecise equals the exactly rounded sum", (a) => {
    for (const [xs, want] of sumCases()) {
        const values = xs.map(Number);
        const got = Math.sumPrecise(values);
        a.ok(Object.is(got, Number(want)), JSON.stringify(xs) + " got " + got + " want " + want);
    }
    for (const bad of [[1, "2"], [1n], [null]]) a.throws(() => Math.sumPrecise(bad), TypeError, String(bad));
});

await t.run();

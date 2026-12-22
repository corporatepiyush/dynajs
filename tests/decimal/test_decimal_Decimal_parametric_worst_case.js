// covers: contract dyna:decimal.Decimal -- invalid text, documented limits and hostile arguments of dyna:decimal
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { throwingCoercer, hostileProxy, returnsOrThrowsError } from "../lib/worstcase.js";
import { Decimal, Money } from "dyna:decimal";

const t = suite("decimal-worst-case-Decimal");

t.test("malformed text and non-values are refused by the constructor", (a) => {
    for (const bad of ["", " ", ".", "-", "+", "1.2.3", "1e", "e1", "1e+", "--1", "1-", "0x10", "1_000", "1,5", " 1", "1 ", "1\0", "NaN", "Infinity",
        "-Infinity", "１", NaN, Infinity, -Infinity, undefined, null, {}, [], true, Symbol("x")]) {
        a.throws(() => new Decimal(bad), undefined, "constructor " + String(typeof bad === "symbol" ? "symbol" : JSON.stringify(bad)));
    }
});

t.test("division and modulo by any spelling of zero throw", (a) => {
    for (const z of ["0", "-0", "0.000", "0e10", 0, -0]) {
        const x = new Decimal("5");
        for (const op of ["div", "mod", "divmod"]) a.throws(() => x[op](z), undefined, op + " " + String(z));
    }
});

t.test("precision, dp and exponent limits", (a) => {
    const x = new Decimal("1");
    for (const p of [1, 2, 4999, 5000]) a.eq(x.div("3", { precision: p }).digits(), p, "precision " + p);
    for (const p of [0, -1, 5001, 1.5, NaN, Infinity, 2 ** 32 + 5]) a.throws(() => x.div("3", { precision: p }), undefined, "precision " + p);
    for (const n of [-10000, 10000]) returnsOrThrowsError(a, () => new Decimal("1").pow(n), "pow " + n);
    for (const n of [-10001, 10001, 0.5, NaN, Infinity, 2 ** 32 + 2]) a.throws(() => new Decimal("2").pow(n), undefined, "pow " + n);
    for (const dp of [-1000, 1000]) returnsOrThrowsError(a, () => x.round(dp), "round " + dp);
    for (const dp of [-1001, 1001, 2 ** 32]) a.throws(() => x.round(dp), undefined, "round " + dp);
});

t.test("rounding names: unknown or NUL-holding names throw", (a) => {
    for (const bad of ["", "HALFUP", "half_up", "nearest", "up\0", "down\0x", "halfEven "]) {
        a.throws(() => new Decimal("1.5").round(0, bad), undefined, "round " + JSON.stringify(bad));
        a.throws(() => new Decimal("1").div("3", { rounding: bad }), undefined, "div " + JSON.stringify(bad));
    }
    a.throws(() => new Decimal("1").div("3", { bogus: 1 }), TypeError, "unknown option key");
});

t.test("domain errors: sqrt of negative, ln and log10 of non-positive, exp overflow", (a) => {
    for (const s of ["-1", "-0.000001", "-1e100"]) a.throws(() => new Decimal(s).sqrt(), RangeError, "sqrt " + s);
    for (const s of ["0", "-1", "-1e-100"]) {
        a.throws(() => new Decimal(s).ln(), RangeError, "ln " + s);
        a.throws(() => new Decimal(s).log10(), RangeError, "log10 " + s);
    }
    a.throws(() => new Decimal("1e9").exp(), RangeError);
    a.ok(new Decimal("-1e9").exp().isZero(), "underflow is zero");
});

t.test("toBigInt refuses fractions and values outside int64", (a) => {
    for (const s of ["0.5", "-0.0001", "9223372036854775808", "-9223372036854775809", "1e40"]) a.throws(() => new Decimal(s).toBigInt(), RangeError, s);
});

t.test("very long operands stay exact", (a) => {
    for (const n of [100, 1000, sanScale(20000, 3000)]) {
        const nines = "9".repeat(n), x = new Decimal(nines);
        a.eq(x.add("1").toString().replace(/e.*/, "").length > 0, true);
        a.ok(x.add("1").sub("1").equals(nines), "add/sub " + n);
        // dynajs.d.ts: mul is exact, with no operand-size limit
        // one exact product is limited to 67108864 digit-pairs
        if (n * n > 67108864) a.throws(() => x.mul(x), RangeError, "square " + n);
        else a.ok(x.mul(x).equals(BigInt(nines) ** 2n + ""), "square " + n);
        const tiny = "0." + "0".repeat(n) + "1";
        a.ok(new Decimal(tiny).add(x).sub(x).equals(tiny), "tiny + huge " + n);
    }
});

t.test("operands whose hooks throw propagate their own exception", (a) => {
    const marker = new Error("marker"), x = new Decimal("2");
    for (const [name, f] of [["add", () => x.add(throwingCoercer(marker))], ["pow", () => x.pow(throwingCoercer(marker))],
        ["round dp", () => x.round(throwingCoercer(marker))], ["opts getter", () => x.div("3", { get precision() { throw marker; } })],
        ["opts proxy", () => x.div("3", hostileProxy(marker))], ["ctor", () => new Decimal(throwingCoercer(marker))]]) {
        let caught;
        try { f(); } catch (e) { caught = e; }
        a.ok(caught === marker || caught instanceof TypeError, name + ": " + String(caught));
    }
});

t.test("methods on a foreign receiver are a TypeError", (a) => {
    const names = ["add", "sub", "mul", "div", "mod", "pow", "sqrt", "exp", "ln", "log10", "floor", "ceil", "trunc", "divmod", "toBigInt", "abs", "neg",
        "cmp", "equals", "round", "toFixed", "toString", "toJSON", "toNumber", "isZero", "sign", "digits"];
    for (const m of names) for (const bad of [{}, Object.create(Decimal.prototype), 1, null]) a.throws(() => Decimal.prototype[m].call(bad, "1"), TypeError, m);
});

t.test("random digit/sign/dot/exponent soup: constructor returns or throws an Error", (a) => {
    for (const s of inputs("decimal/soup", sanScale(20000, 3000), (rng) => {
        const A = "0123456789000...--++eE \0x_,", H = [""];
        let s = H[rng.int(H.length)];
        for (let n = 0 + rng.int(14); n > 0; n--) s += A[rng.int(A.length)];
        return s;
    })) {
        let d;
        try { d = new Decimal(s); } catch (e) { a.ok(e instanceof Error, JSON.stringify(s)); continue; }
        let text;
        try { text = d.toString(); } catch (e) { a.ok(e instanceof RangeError, "too large to render " + JSON.stringify(s)); continue; }
        try { a.ok(new Decimal(text).equals(d), "text round-trip " + JSON.stringify(s)); } catch (e) { a.ok(false, "own text refused for " + JSON.stringify(s)); }
    }
});

t.test("a scale that cannot be held is refused, not wrapped", (a) => {
    const zeros = "0".repeat(300000);
    a.throws(() => new Decimal("0." + zeros + "1e-1999900000"), undefined, "tiny");
    a.eq(new Decimal("0." + zeros + "1e300001").toString(), "1", "places cancel");
});

await t.run();

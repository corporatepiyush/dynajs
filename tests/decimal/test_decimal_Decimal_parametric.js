// covers: contract dyna:decimal.Decimal -- every Decimal operation and rounding mode against saved exact-arithmetic vectors
import "./data_decimal.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { Decimal, Money } from "dyna:decimal";

const t = suite("decimal-vectors-parametric-Decimal");
const V = load("decimal/decimal");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 5) === 0);

/** Positional text with no redundant zeros and no negative zero, whatever form the engine chose to print. */
function canon(s) {
    const m = /^(-?)(\d*)(?:\.(\d*))?(?:[eE]([+-]?\d+))?$/.exec(s);
    if (!m) return "unparsable:" + s;
    let digits = m[2] + (m[3] || ""), exp = Number(m[4] || 0) - (m[3] || "").length;
    digits = digits.replace(/^0+/, "");
    if (digits === "") return "0";
    while (digits.endsWith("0")) { digits = digits.slice(0, -1); exp++; }
    if (exp >= 0) digits += "0".repeat(exp);
    else { digits = digits.padStart(1 - exp, "0"); digits = digits.slice(0, exp) + "." + digits.slice(exp); }
    return m[1] + digits;
}
const is = (a, d, want, msg) => a.eq(canon(d.toString()), want, msg);

t.test("add, sub, mul are exact with Decimal, string operands", (a) => {
    for (const [x, y, sum, diff, prod] of part(V.binary)) {
        const d = new Decimal(x), e = new Decimal(y);
        is(a, d.add(e), sum, x + " + " + y); is(a, d.add(y), sum);
        is(a, d.sub(e), diff, x + " - " + y); is(a, d.sub(y), diff);
        is(a, d.mul(e), prod, x + " * " + y); is(a, e.mul(x), prod, "commuted");
        is(a, d.add(e, { precision: 1 }), sum, "add ignores precision");
    }
});

t.test("cmp and equals", (a) => {
    for (const [x, y, , , , c] of part(V.binary)) {
        const d = new Decimal(x);
        a.eq(d.cmp(y), c, x + " cmp " + y);
        a.eq(new Decimal(y).cmp(d), 0 - c);
        a.eq(d.equals(y), c === 0, x + " equals " + y);
    }
});

t.test("divmod and mod: truncated quotient, dividend-signed remainder", (a) => {
    for (const [x, y, , , , , q, m] of part(V.binary)) {
        if (q === undefined) continue;
        const d = new Decimal(x);
        const [dq, dm] = d.divmod(y);
        is(a, dq, q, x + " divmod q " + y); is(a, dm, m, x + " divmod r " + y);
        is(a, d.mod(y), m, x + " mod " + y);
    }
});

for (const [k, mode] of V.modes.entries()) {
    t.test("div rounding " + mode + " at vector precisions", (a) => {
        for (const [x, y, precision, want] of part(V.divs)) is(a, new Decimal(x).div(y, { precision, rounding: mode }), want[k], `${x}/${y} p=${precision}`);
    });
    t.test("round and toFixed " + mode, (a) => {
        for (const v of part(V.unary)) {
            const d = new Decimal(v.a);
            is(a, d.round(v.dp, mode), v.round[k], v.a + " round " + v.dp);
            if (v.dp >= 0) a.eq(d.toFixed(v.dp, mode), v.fixed[k], v.a + " toFixed " + v.dp);
        }
    });
}

t.test("default rounding: round is halfEven, toFixed is halfUp", (a) => {
    for (const v of part(V.unary)) {
        is(a, new Decimal(v.a).round(v.dp), v.round[V.modes.indexOf("halfEven")], v.a + " round " + v.dp);
        if (v.dp >= 0) a.eq(new Decimal(v.a).toFixed(v.dp), v.fixed[V.modes.indexOf("halfUp")], v.a + " toFixed " + v.dp);
    }
});

t.test("floor, ceil, trunc, abs, neg, sign, digits, isZero, toNumber, toJSON", (a) => {
    for (const v of part(V.unary)) {
        const d = new Decimal(v.a);
        is(a, d.floor(), v.floor, "floor " + v.a); is(a, d.ceil(), v.ceil, "ceil " + v.a); is(a, d.trunc(), v.trunc, "trunc " + v.a);
        is(a, d.abs(), v.abs, "abs " + v.a); is(a, d.neg(), v.neg, "neg " + v.a);
        a.eq(d.sign(), v.sign, "sign " + v.a);
        a.eq(d.isZero(), v.sign === 0, "isZero " + v.a);
        if (v.sign !== 0) a.eq(d.digits(), v.digits, "digits " + v.a);
        a.eq(d.toNumber(), Number(v.a), "toNumber " + v.a);
        a.eq(d.toJSON(), d.toString());
        is(a, new Decimal(d), canon(v.a), "copy " + v.a);
    }
});

t.test("pow with non-negative integer exponents is exact at sufficient precision", (a) => {
    for (const [x, n, want] of part(V.pows)) is(a, new Decimal(x).pow(n, { precision: 5000 }), want, x + "^" + n);
});

t.test("sqrt is correctly rounded half-even at vector precisions", (a) => {
    for (const [x, precision, want] of part(V.roots)) is(a, new Decimal(x).sqrt({ precision }), want, `sqrt ${x} p=${precision}`);
});

t.test("exp, ln and log10 are correctly rounded at vector precisions", (a) => {
    for (const [x, y, precision, ex, ln, lg] of part(V.trans)) {
        is(a, new Decimal(x).exp({ precision }), ex, `exp ${x} p=${precision}`);
        is(a, new Decimal(y).ln({ precision }), ln, `ln ${y} p=${precision}`);
        is(a, new Decimal(y).log10({ precision }), lg, `log10 ${y} p=${precision}`);
    }
});

t.test("a JS number constructs through its shortest round-trip text", (a) => {
    const numbers = inputs("decimal/doubles", sanScale(5000, 800), (rng, i) => {
        const dv = new DataView(new ArrayBuffer(8));
        dv.setUint32(0, rng.u32()); dv.setUint32(4, rng.u32());
        return i % 2 ? dv.getFloat64(0) : (rng.u32() - 2 ** 31) / 10 ** rng.int(12);
    });
    for (const n of numbers) {
        if (!Number.isFinite(n)) continue;
        a.eq(canon(new Decimal(n).toString()), canon(String(n)), String(n));
        a.eq(new Decimal(n).toNumber(), n === 0 ? 0 : n);
    }
});

t.test("toBigInt over the int64 range", (a) => {
    for (let b = 0n; b < 63n; b++) for (const v of [1n << b, (1n << b) - 1n, -(1n << b)]) a.eq(new Decimal(String(v)).toBigInt(), v);
    a.eq(new Decimal("-9223372036854775808").toBigInt(), -(1n << 63n));
    a.eq(new Decimal("12.000").toBigInt(), 12n);
});

await t.run();

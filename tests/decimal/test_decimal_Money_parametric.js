// covers: contract dyna:decimal.Money -- every Decimal operation and rounding mode against saved exact-arithmetic vectors
import "./data_decimal.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { Decimal, Money } from "dyna:decimal";

const t = suite("decimal-vectors-parametric-Money");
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

t.test("Money: fromString, fromMinor, fromDecimal, arithmetic and printing agree with integer arithmetic", (a) => {
    const list = inputs("decimal/money", sanScale(3000, 600), (rng, i) => [i % 3 === 0 ? rng.int(5) : 2, rng.int(2) ? rng.int(1000000000) - 500000000 : rng.int(200) - 100, rng.int(100000) - 50000, rng.int(50) - 25]);
    for (const [digits, minor, other, mult] of list) {
        const show = (m) => {
            let s = String(Math.abs(m)).padStart(digits + 1, "0");
            if (digits) s = s.slice(0, -digits) + "." + s.slice(-digits);
            return (m < 0 ? "-" : "") + s;
        };
        const o = { minorDigits: digits };
        const x = new Money(minor, "usd", o), y = new Money(other, "USD", o);
        a.eq(x.currency(), "USD");
        a.eq(x.amount(), minor);
        a.eq(x.toString(), show(minor), "toString " + minor + "/" + digits);
        a.eq(x.toJSON(), x.toString());
        a.eq(x.add(y).amount(), minor + other); a.eq(x.sub(y).amount(), minor - other);
        a.eq(x.mul(mult).amount(), minor * mult + 0);
        a.eq(x.cmp(y), Math.sign(minor - other)); a.eq(x.equals(y), minor === other);
        a.eq(Money.fromString(show(minor), "USD", o).amount(), minor, "fromString " + show(minor));
        a.eq(Money.fromMinor(minor, "USD", o).amount(), minor);
        a.eq(Money.fromMinor(BigInt(minor), "USD", o).amount(), minor);
        a.eq(Money.fromDecimal(new Decimal(show(minor)), "USD", o).amount(), minor);
        a.eq(canon(x.toDecimal().toString()), canon(show(minor)));
    }
});

t.test("Money.allocate: shares sum to the original and each is within one unit of exact proportion", (a) => {
    const list = inputs("decimal/allocations", sanScale(4000, 800), (rng) => [rng.int(2000001) - 1000000, Array.from({ length: 1 + rng.int(12) }, () => rng.int(rng.bool() ? 5 : 1000))]);
    for (const [total, shares] of list) {
        const sum = shares.reduce((p, q) => p + q, 0);
        if (sum === 0) continue;
        const parts = new Money(total, "EUR").allocate(shares).map((m) => m.amount());
        a.eq(parts.length, shares.length);
        a.eq(parts.reduce((p, q) => p + q, 0), total, "sum " + total + " " + shares);
        a.ok(parts.every((p, k) => Math.abs(p - (total * shares[k]) / sum) < 1.000001), "proportion " + total + " " + shares + " -> " + parts);
    }
});

await t.run();

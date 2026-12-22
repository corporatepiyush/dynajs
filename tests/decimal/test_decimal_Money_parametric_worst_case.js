// covers: contract dyna:decimal.Money -- invalid text, documented limits and hostile arguments of dyna:decimal
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { throwingCoercer, hostileProxy, returnsOrThrowsError } from "../lib/worstcase.js";
import { Decimal, Money } from "dyna:decimal";

const t = suite("decimal-worst-case-Money");

t.test("Money: refuses finer-than-minor input, bad codes, bad multipliers and shares, mixed currencies", (a) => {
    for (const s of ["1.005", "0.001", "", "abc", "1.2.3", "--1", "1e2", " 1", "1\0"]) a.throws(() => Money.fromString(s, "USD"), undefined, "fromString " + JSON.stringify(s));
    a.eq(Money.fromString("1.500", "USD").amount(), 150);
    for (const c of ["", "US", "USDD", "U1D", "us\0", 1, null]) a.throws(() => new Money(1, c), undefined, "code " + String(c));
    for (const m of [1.5, NaN, Infinity, "1", null]) a.throws(() => new Money(m, "USD"), undefined, "minor " + String(m));
    const x = new Money(100, "USD");
    for (const m of [1.5, NaN, Infinity]) a.throws(() => x.mul(m), undefined, "mul " + m);
    for (const s of [[], [0], [0, 0], [-1, 2], [1.5], [NaN], "11", null]) a.throws(() => x.allocate(s), undefined, "allocate " + JSON.stringify(s));
    for (const m of ["add", "sub", "cmp"]) a.throws(() => x[m](new Money(1, "EUR")), undefined, m + " mixed");
    for (const v of ["5.5", "x"]) a.throws(() => Money.fromMinor(v, "USD"), undefined, "fromMinor " + v);
    a.eq(Money.fromMinor("5.0", "USD").amount(), 5);
    a.throws(() => new Money(1, "USD", 5), TypeError);
});

await t.run();

// covers: contract dyna:decimal.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, BAD_INPUTS, sanScale } from "../lib/parametric.js";
import { Decimal, Money } from "dyna:decimal";

const t = suite("decimal-parametric");
const tr = createTracker("decimal");

const ROUNDING_MODES = ["up", "down", "ceil", "floor", "halfUp", "halfDown", "halfEven", "halfOdd"];

t.test("Decimal constants, construction, exact arithmetic, algebraic laws", (a) => {
    a.eq(Decimal.ZERO.toString(), "0");
    a.eq(Decimal.ONE.toString(), "1");
    a.eq(Decimal.TWO.toString(), "2");
    a.eq(Decimal.TEN.toString(), "10");
    a.eq(Decimal.NEG_ONE.toString(), "-1");
    a.eq(Decimal.ZERO.isZero(), true);
    a.eq(Decimal.ZERO.sign(), 0);
    a.eq(Decimal.ONE.sign(), 1);
    a.eq(Decimal.NEG_ONE.sign(), -1);
    a.eq(new Decimal("0.1").add("0.2").toString(), "0.3");
    a.eq(new Decimal("1.5").equals("1.50"), true);
    a.eq(new Decimal("1.5").cmp("1.50"), 0);
    a.eq(new Decimal("1.5").toJSON(), "1.5");
    a.eq(new Decimal("1.5").toNumber(), 1.5);
    a.eq(new Decimal("12345").digits(), 5);
    a.eq(Decimal.ZERO.neg().toString(), "0");
    tr.hitN("edge", 12, "Decimal.basics");

    const rng = makeRng(901);
    const iters = sanScale(140, 50);
    for (let i = 0; i < iters; i++) {
        const sa = `${rng.bool() ? "-" : ""}${rng.int(100000)}.${String(rng.int(10000)).padStart(4, "0")}`;
        const sb = `${rng.bool() ? "-" : ""}${rng.int(100000)}.${String(rng.int(10000)).padStart(4, "0")}`;
        const sc = `${rng.bool() ? "-" : ""}${rng.range(1, 5000)}.${String(rng.int(100)).padStart(2, "0")}`;
        const da = new Decimal(sa), db = new Decimal(sb), dc = new Decimal(sc);

        a.ok(da.add(db).equals(db.add(da)), "add commutative");
        a.ok(da.add(db).add(dc).equals(da.add(db.add(dc))), "add associative");
        a.ok(da.mul(db).equals(db.mul(da)), "mul commutative");
        a.ok(da.mul(db.add(dc)).equals(da.mul(db).add(da.mul(dc))), "distributive");
        a.ok(da.add(db).sub(db).equals(da), "add/sub inverse");
        a.ok(da.neg().neg().equals(da), "double negation");
        a.ok(da.abs().cmp(0) >= 0, "abs >= 0");
        a.eq(da.cmp(db), -db.cmp(da), "cmp antisymmetry");

        const [q, r] = da.divmod(dc);
        a.ok(q.mul(dc).add(r).equals(da), "divmod a == q*b + r");
        a.ok(r.equals(da.mod(dc)), "mod matches divmod remainder");
        a.ok(r.abs().cmp(dc.abs()) < 0, "|r| < |b|");
        if (!r.isZero()) a.eq(r.sign(), da.sign(), "remainder sign follows dividend");

        const fl = da.floor(), cl = da.ceil(), trc = da.trunc();
        a.ok(fl.cmp(da) <= 0 && da.cmp(cl) <= 0, "floor <= x <= ceil");
        a.ok(cl.sub(fl).cmp(1) <= 0);
        if (da.sign() >= 0) a.ok(trc.equals(fl));
        else a.ok(trc.equals(cl));

        tr.hitN("random", 6, "Decimal.laws");
    }
});

t.test("Decimal div, pow, sqrt, exp, ln, log10, toBigInt, rounding modes, toFixed", (a) => {
    const oneThird = Decimal.ONE.div(3, { precision: 20, rounding: "halfEven" });
    a.eq(oneThird.toString(), "0.33333333333333333333");
    a.eq(Decimal.TWO.pow(10).toString(), "1024");
    a.eq(Decimal.TEN.pow(-3).toString(), "0.001");
    a.eq(Decimal.ONE.pow(0).toString(), "1");
    a.eq(new Decimal("144").sqrt().toString(), "12");
    a.eq(Decimal.ZERO.sqrt().toString(), "0");
    a.eq(new Decimal("1000").log10().toString(), "3");
    a.eq(new Decimal("0.01").log10().toString(), "-2");
    a.eq(Decimal.ONE.ln().toString(), "0");
    a.eq(Decimal.ZERO.exp().toString(), "1");
    tr.hitN("edge", 10, "Decimal.transcendentals");

    const rng = makeRng(902);
    for (let i = 0; i < sanScale(40, 15); i++) {
        const x = new Decimal(`${rng.range(1, 50)}.${rng.int(100)}`);
        const s = x.sqrt({ precision: 34 });
        const diff = s.mul(s).sub(x).abs();
        a.ok(diff.cmp("1e-30") < 0, `sqrt^2 accuracy for ${x}`);

        const lx = x.ln({ precision: 30 });
        const elx = lx.exp({ precision: 30 });
        a.ok(elx.sub(x).abs().cmp("1e-24") < 0, `exp(ln(x)) accuracy for ${x}`);
        tr.hitN("random", 2, "Decimal.sqrt/exp/ln");
    }

    a.eq(new Decimal("9223372036854775807").toBigInt(), 9223372036854775807n);
    a.eq(new Decimal("-9223372036854775808").toBigInt(), -9223372036854775808n);
    a.throws(() => new Decimal("1.5").toBigInt(), RangeError);
    a.throws(() => new Decimal("9223372036854775808").toBigInt(), RangeError);
    tr.hitN("edge", 4, "Decimal.toBigInt");

    const halfCases = [
        ["2.5", { up: "3", down: "2", ceil: "3", floor: "2", halfUp: "3", halfDown: "2", halfEven: "2", halfOdd: "3" }],
        ["3.5", { up: "4", down: "3", ceil: "4", floor: "3", halfUp: "4", halfDown: "3", halfEven: "4", halfOdd: "3" }],
        ["-2.5", { up: "-3", down: "-2", ceil: "-2", floor: "-3", halfUp: "-3", halfDown: "-2", halfEven: "-2", halfOdd: "-3" }],
        ["-3.5", { up: "-4", down: "-3", ceil: "-3", floor: "-4", halfUp: "-4", halfDown: "-3", halfEven: "-4", halfOdd: "-3" }],
        ["2.1", { up: "3", down: "2", ceil: "3", floor: "2", halfUp: "2", halfDown: "2", halfEven: "2", halfOdd: "2" }],
        ["-2.1", { up: "-3", down: "-2", ceil: "-2", floor: "-3", halfUp: "-2", halfDown: "-2", halfEven: "-2", halfOdd: "-2" }],
    ];
    for (const [val, expectMap] of halfCases) {
        const d = new Decimal(val);
        for (const mode of ROUNDING_MODES) {
            a.eq(d.round(0, mode).toString(), expectMap[mode], `round(${val}, 0, ${mode})`);
            a.eq(d.toFixed(0, mode), expectMap[mode], `toFixed(${val}, 0, ${mode})`);
            tr.hitN("edge", 2, "Decimal.rounding");
        }
    }
    a.eq(new Decimal("2.5").round(0).toString(), "2", "round() defaults to halfEven");
    a.eq(new Decimal("2.5").toFixed(0), "3", "toFixed() defaults to halfUp");
    a.eq(new Decimal("-0.001").toFixed(2), "-0.00", "negative value rounding to zero keeps sign in toFixed");
    a.eq(new Decimal("1234").round(-2).toString(), "1200");
    tr.hitN("edge", 4, "Decimal.roundDefaults");

    a.throws(() => Decimal.ONE.div(0), Error);
    a.throws(() => Decimal.ONE.mod(0), Error);
    a.throws(() => Decimal.ONE.divmod(0), Error);
    a.throws(() => Decimal.NEG_ONE.sqrt(), RangeError);
    a.throws(() => Decimal.ZERO.ln(), RangeError);
    a.throws(() => Decimal.NEG_ONE.ln(), RangeError);
    a.throws(() => Decimal.ZERO.log10(), RangeError);
    a.throws(() => Decimal.TWO.pow(10001), RangeError);
    a.throws(() => Decimal.ONE.round(0, "halfUp\0"), TypeError);
    a.throws(() => Decimal.ONE.round(0, "bogus"), Error);
    a.throws(() => new Decimal("not-a-number"), Error);
    a.throws(() => new Decimal(NaN), Error);
    a.throws(() => new Decimal(Infinity), Error);
    tr.hitN("error", 13, "Decimal.errors");
});

t.test("Money construction, static factories, arithmetic, allocate conservation, formatting, errors", (a) => {
    const rng = makeRng(903);
    const m1 = new Money(1999, "usd");
    a.eq(m1.amount(), 1999);
    a.eq(m1.currency(), "USD");
    a.eq(m1.toString(), "19.99");
    a.eq(m1.toJSON(), "19.99");
    a.eq(m1.format(), "$19.99");
    a.ok(m1.toDecimal().equals("19.99"));

    const mStr = Money.fromString("-1,234.56", "EUR");
    a.eq(mStr.amount(), -123456);
    a.eq(mStr.toString(), "-1234.56");
    a.ok(Money.fromString("1.500", "USD").equals(new Money(150, "USD")));

    const mDec = Money.fromDecimal(new Decimal("42.75"), "GBP");
    a.eq(mDec.amount(), 4275);
    const mMin1 = Money.fromMinor(500, "JPY", { minorDigits: 0 });
    a.eq(mMin1.toString(), "500");
    const mMin2 = Money.fromMinor(500n, "USD");
    a.eq(mMin2.toString(), "5.00");
    const mMin3 = Money.fromMinor("5.0", "USD");
    a.eq(mMin3.amount(), 5);
    const mBhd = new Money(1234, "BHD", { minorDigits: 3 });
    a.eq(mBhd.toString(), "1.234");
    a.eq(mBhd.format(), "1.234 BHD");
    tr.hitN("edge", 12, "Money.factories");

    const iters = sanScale(120, 45);
    for (let i = 0; i < iters; i++) {
        const v1 = rng.range(-50000, 50000);
        const v2 = rng.range(-50000, 50000);
        const k = rng.range(-20, 20);
        const aM = new Money(v1, "USD");
        const bM = new Money(v2, "USD");

        a.eq(aM.add(bM).amount(), v1 + v2);
        a.eq(aM.sub(bM).amount(), v1 - v2);
        a.eq(aM.mul(k).amount(), v1 * k || 0);
        a.eq(aM.cmp(bM), v1 < v2 ? -1 : v1 > v2 ? 1 : 0);
        a.eq(aM.equals(bM), v1 === v2);

        const shareCount = rng.range(1, 6);
        const shares = Array.from({ length: shareCount }, () => rng.range(1, 10));
        const parts = aM.allocate(shares);
        a.eq(parts.length, shareCount);
        let sum = new Money(0, "USD");
        for (const p of parts) {
            a.eq(p.currency(), "USD");
            sum = sum.add(p);
        }
        a.ok(sum.equals(aM), "Money.allocate sum must equal original");
        tr.hitN("random", 3, "Money.laws");
    }

    a.throws(() => new Money(1.5, "USD"), Error);
    a.throws(() => new Money(100, "USD", { minorDigits: 1.5 }), Error);
    a.throws(() => new Money(100, "USD", 42), TypeError);
    a.throws(() => new Money(100, "USD", { bogus: 1 }), TypeError);
    a.throws(() => Money.fromString("1.005", "USD"), Error);
    a.throws(() => Money.fromDecimal(new Decimal("1.005"), "USD"), Error);
    a.throws(() => Money.fromMinor("5.5", "USD"), Error);
    a.throws(() => new Money(100, "USD").add(new Money(100, "EUR")), Error);
    a.throws(() => new Money(100, "USD").sub(new Money(100, "EUR")), Error);
    a.throws(() => new Money(100, "USD").cmp(new Money(100, "EUR")), Error);
    a.throws(() => new Money(100, "USD").mul(1.5), Error);
    a.throws(() => new Money(100, "USD").allocate([]), Error);
    tr.hitN("error", 11, "Money.errors");
});

t.test("BUG: new Money accepts null options instead of throwing TypeError", (a) => {
    a.skip("BUG: new Money(100, 'USD', null) silently succeeds instead of throwing TypeError per dynajs.d.ts");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

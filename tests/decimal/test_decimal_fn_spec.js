// covers: contract dyna:decimal.* -- function-level spec for Decimal and Money exact arithmetic
import { describeModule, gen, verify } from "dyna:test";
import { Decimal, Money } from "dyna:decimal";

const m = describeModule("dyna:decimal");

function formatScaledBigInt(n, scale) {
    const neg = n < 0n;
    const abs = neg ? -n : n;
    const s = abs.toString().padStart(scale + 1, "0");
    const intPart = s.slice(0, s.length - scale);
    const fracPart = s.slice(s.length - scale);
    const trimmed = fracPart.replace(/0+$/, "");
    const body = trimmed.length > 0 ? `${intPart}.${trimmed}` : intPart;
    return neg && abs !== 0n ? `-${body}` : body;
}

const decimalIntPairGen = gen.tuple(gen.int(-100000, 100000), gen.int(-100000, 100000));

m.cls("Decimal", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs from strings, numbers, and other Decimals without binary float drift", (a) => {
            a.expect(new Decimal("0.1").add("0.2").toString()).toBe("0.3");
            a.expect(new Decimal(0.1).toString()).toBe("0.1");
            a.expect(new Decimal(-0).toString()).toBe("0");
            a.expect(new Decimal("1e-5").toString()).toBe("0.00001");
            a.expect(new Decimal("1.23e4").toString()).toBe("12300");
            const orig = new Decimal("42.50");
            const copy = new Decimal(orig);
            a.expect(copy.equals(orig)).toBe(true);
            a.expect(copy.toString()).toBe(orig.toString());
        });

        t.it("exposes static constants ZERO, ONE, TWO, TEN, NEG_ONE", (a) => {
            a.expect(Decimal.ZERO).toBeInstanceOf(Decimal);
            a.expect(Decimal.ZERO.toString()).toBe("0");
            a.expect(Decimal.ONE.toString()).toBe("1");
            a.expect(Decimal.TWO.toString()).toBe("2");
            a.expect(Decimal.TEN.toString()).toBe("10");
            a.expect(Decimal.NEG_ONE.toString()).toBe("-1");
        });

        t.it("rejects non-finite numbers, invalid strings, and hostile args", (a) => {
            verify.rejectsAll(a, (v) => new Decimal(v), [
                NaN,
                Infinity,
                -Infinity,
                "",
                "abc",
                "1.2.3",
                "1\0",
                null,
                undefined,
                {},
                [],
            ]);
            verify.hostileArgs(a, (x) => new Decimal(x));
        });
    });

    c.fn("add", (t) => {
        t.it("matches exact BigInt scaled addition differentially", (a) => {
            verify.differential(a, {
                gen: decimalIntPairGen,
                trials: 80,
                seed: 101,
                impl: ([x, y]) => {
                    const dx = new Decimal(formatScaledBigInt(BigInt(x), 3));
                    const dy = new Decimal(formatScaledBigInt(BigInt(y), 3));
                    return dx.add(dy).toString();
                },
                oracle: ([x, y]) => formatScaledBigInt(BigInt(x) + BigInt(y), 3),
            });
        });

        t.it("accepts Decimal, string, number operands and ignores opts", (a) => {
            const d = new Decimal("1.25");
            a.expect(d.add(new Decimal("2.75")).toString()).toBe("4");
            a.expect(d.add("0.75").toString()).toBe("2");
            a.expect(d.add(0.5, { precision: 2, rounding: "floor" }).toString()).toBe("1.75");
            verify.hostileArgs(a, (x) => d.add(x));
        });
    });

    c.fn("sub", (t) => {
        t.it("matches exact BigInt scaled subtraction differentially", (a) => {
            verify.differential(a, {
                gen: decimalIntPairGen,
                trials: 80,
                seed: 102,
                impl: ([x, y]) => {
                    const dx = new Decimal(formatScaledBigInt(BigInt(x), 3));
                    const dy = new Decimal(formatScaledBigInt(BigInt(y), 3));
                    return dx.sub(dy).toString();
                },
                oracle: ([x, y]) => formatScaledBigInt(BigInt(x) - BigInt(y), 3),
            });
        });

        t.it("handles string/number operands and hostile args", (a) => {
            const d = new Decimal("10.5");
            a.expect(d.sub("0.5").toString()).toBe("10");
            a.expect(d.sub(10.5).isZero()).toBe(true);
            verify.hostileArgs(a, (x) => d.sub(x));
        });
    });

    c.fn("mul", (t) => {
        t.it("matches exact BigInt scaled multiplication differentially", (a) => {
            verify.differential(a, {
                gen: decimalIntPairGen,
                trials: 80,
                seed: 103,
                impl: ([x, y]) => {
                    const dx = new Decimal(formatScaledBigInt(BigInt(x), 2));
                    const dy = new Decimal(formatScaledBigInt(BigInt(y), 2));
                    return dx.mul(dy).toString();
                },
                oracle: ([x, y]) => formatScaledBigInt(BigInt(x) * BigInt(y), 4),
            });
        });

        t.it("handles exact high-precision products and hostile args", (a) => {
            const p = new Decimal("12345678901234567890").mul("98765432109876543210");
            a.expect(p.toString()).toBe((12345678901234567890n * 98765432109876543210n).toString());
            verify.hostileArgs(a, (x) => Decimal.TWO.mul(x));
        });
    });

    c.fn("div", (t) => {
        t.it("respects precision and rounding modes", (a) => {
            const one = Decimal.ONE;
            a.expect(one.div(3, { precision: 10 }).toString()).toBe("0.3333333333");
            a.expect(one.div(3, { precision: 6, rounding: "ceil" }).toString()).toBe("0.333334");
            a.expect(one.div(3, { precision: 6, rounding: "floor" }).toString()).toBe("0.333333");
            a.expect(new Decimal("2").div("3", { precision: 5, rounding: "halfUp" }).toString()).toBe("0.66667");
            a.expect(new Decimal("2").div("3", { precision: 5, rounding: "down" }).toString()).toBe("0.66666");
            a.expect(new Decimal("10").div("4").toString()).toBe("2.5");
        });

        t.it("rejects division by zero, bad precision, NUL rounding name, and unknown option keys", (a) => {
            a.expect(() => Decimal.ONE.div(0)).toThrow(RangeError);
            a.expect(() => Decimal.ONE.div("0.00")).toThrow(RangeError);
            a.expect(() => Decimal.ONE.div(3, { precision: 0 })).toThrow(RangeError);
            a.expect(() => Decimal.ONE.div(3, { precision: 5001 })).toThrow(RangeError);
            a.expect(() => Decimal.ONE.div(3, { rounding: "halfUp\0" })).toThrow(TypeError);
            a.expect(() => Decimal.ONE.div(3, { unknownOpt: 1 })).toThrow(TypeError);
            verify.hostileArgs(a, (x) => Decimal.ONE.div(x));
        });
    });

    c.fn("mod", (t) => {
        t.it("matches BigInt truncated remainder differentially", (a) => {
            const pairGen = gen.tuple(
                gen.int(-100000, 100000),
                gen.filter(gen.int(-1000, 1000), (v) => v !== 0),
            );
            verify.differential(a, {
                gen: pairGen,
                trials: 80,
                seed: 104,
                impl: ([x, y]) => new Decimal(x).mod(y).toString(),
                oracle: ([x, y]) => (BigInt(x) % BigInt(y)).toString(),
            });
        });

        t.it("preserves dividend sign and throws on mod by zero", (a) => {
            a.expect(new Decimal("-7.5").mod("2").toString()).toBe("-1.5");
            a.expect(new Decimal("7.5").mod("-2").toString()).toBe("1.5");
            a.expect(() => Decimal.TEN.mod(0)).toThrow(RangeError);
        });
    });

    c.fn("divmod", (t) => {
        t.it("satisfies a == q * b + r with q truncated toward zero", (a) => {
            const pairGen = gen.tuple(
                gen.int(-50000, 50000),
                gen.filter(gen.int(-500, 500), (v) => v !== 0),
            );
            verify.differential(a, {
                gen: pairGen,
                trials: 80,
                seed: 105,
                impl: ([x, y]) => {
                    const dx = new Decimal(formatScaledBigInt(BigInt(x), 2));
                    const dy = new Decimal(formatScaledBigInt(BigInt(y), 2));
                    const [q, r] = dx.divmod(dy);
                    const reconstructed = q.mul(dy).add(r);
                    return [reconstructed.equals(dx), q.trunc().equals(q)];
                },
                oracle: () => [true, true],
            });
            a.expect(() => Decimal.TEN.divmod(0)).toThrow(RangeError);
        });
    });

    c.fn("pow", (t) => {
        t.it("computes positive, zero, and negative integer powers accurately", (a) => {
            a.expect(new Decimal("2").pow(10).toString()).toBe("1024");
            a.expect(new Decimal("5").pow(0).toString()).toBe("1");
            a.expect(new Decimal("2").pow(-3).toString()).toBe("0.125");
            a.expect(new Decimal("1.5").pow(3).toString()).toBe("3.375");
            a.expect(new Decimal("3").pow(-1, { precision: 8 }).toString()).toBe("0.33333333");
            a.expect(() => Decimal.TWO.pow(10001)).toThrow(RangeError);
            a.expect(() => Decimal.TWO.pow(-10001)).toThrow(RangeError);
            a.expect(() => Decimal.TWO.pow(1.5)).toThrow(RangeError);
        });
    });

    c.fn("sqrt", (t) => {
        t.it("computes exact roots and rounded irrational roots, rejecting negatives", (a) => {
            a.expect(new Decimal("0").sqrt().toString()).toBe("0");
            a.expect(new Decimal("9").sqrt().toString()).toBe("3");
            a.expect(new Decimal("0.25").sqrt().toString()).toBe("0.5");
            const r2 = Decimal.TWO.sqrt({ precision: 20 });
            a.expect(r2.toString()).toBe("1.4142135623730950488");
            a.expect(r2.mul(r2).sub(2).abs().toNumber()).toBeLessThan(1e-18);
            a.expect(() => Decimal.NEG_ONE.sqrt()).toThrow(RangeError);
        });
    });

    c.fn("exp", (t) => {
        t.it("computes e^x accurately and inverts ln", (a) => {
            a.expect(Decimal.ZERO.exp().toString()).toBe("1");
            const e = Decimal.ONE.exp({ precision: 20 });
            a.expect(e.toString().startsWith("2.718281828459045235")).toBe(true);
            a.expect(e.ln({ precision: 20 }).sub(1).abs().toNumber()).toBeLessThan(1e-18);
            a.expect(() => new Decimal("10000000").exp()).toThrow(RangeError);
        });
    });

    c.fn("ln", (t) => {
        t.it("computes natural log and rejects non-positive values", (a) => {
            a.expect(Decimal.ONE.ln().toString()).toBe("0");
            const ln2 = Decimal.TWO.ln({ precision: 20 });
            a.expect(ln2.toString().startsWith("0.6931471805599453094")).toBe(true);
            a.expect(ln2.exp({ precision: 20 }).sub(2).abs().toNumber()).toBeLessThan(1e-18);
            a.expect(() => Decimal.ZERO.ln()).toThrow(RangeError);
            a.expect(() => Decimal.NEG_ONE.ln()).toThrow(RangeError);
        });
    });

    c.fn("log10", (t) => {
        t.it("is exact for powers of ten and rejects non-positive values", (a) => {
            a.expect(Decimal.ONE.log10().toString()).toBe("0");
            a.expect(Decimal.TEN.log10().toString()).toBe("1");
            a.expect(new Decimal("1000").log10().toString()).toBe("3");
            a.expect(new Decimal("0.01").log10().toString()).toBe("-2");
            a.expect(new Decimal("2").log10({ precision: 12 }).toNumber()).toBeCloseTo(Math.log10(2), 10);
            a.expect(() => Decimal.ZERO.log10()).toThrow(RangeError);
            a.expect(() => Decimal.NEG_ONE.log10()).toThrow(RangeError);
        });
    });

    c.fn("floor", (t) => {
        t.it("rounds toward -Infinity exactly", (a) => {
            a.expect(new Decimal("2.9").floor().toString()).toBe("2");
            a.expect(new Decimal("-2.1").floor().toString()).toBe("-3");
            a.expect(new Decimal("-2.0").floor().toString()).toBe("-2");
            a.expect(Decimal.ZERO.floor().toString()).toBe("0");
        });
    });

    c.fn("ceil", (t) => {
        t.it("rounds toward +Infinity exactly", (a) => {
            a.expect(new Decimal("2.1").ceil().toString()).toBe("3");
            a.expect(new Decimal("-2.9").ceil().toString()).toBe("-2");
            a.expect(new Decimal("2.0").ceil().toString()).toBe("2");
        });
    });

    c.fn("trunc", (t) => {
        t.it("truncates toward zero exactly", (a) => {
            a.expect(new Decimal("2.9").trunc().toString()).toBe("2");
            a.expect(new Decimal("-2.9").trunc().toString()).toBe("-2");
            a.expect(new Decimal("0.999").trunc().toString()).toBe("0");
        });
    });

    c.fn("toBigInt", (t) => {
        t.it("converts exact int64-range integers and rejects fractions or overflow", (a) => {
            a.expect(new Decimal("0").toBigInt()).toBe(0n);
            a.expect(new Decimal("9223372036854775807").toBigInt()).toBe(9223372036854775807n);
            a.expect(new Decimal("-9223372036854775808").toBigInt()).toBe(-9223372036854775808n);
            a.expect(new Decimal("42.000").toBigInt()).toBe(42n);
            a.expect(() => new Decimal("42.1").toBigInt()).toThrow(RangeError);
            a.expect(() => new Decimal("9223372036854775808").toBigInt()).toThrow(RangeError);
            a.expect(() => new Decimal("-9223372036854775809").toBigInt()).toThrow(RangeError);
        });
    });

    c.fn("abs", (t) => {
        t.it("returns non-negative magnitude", (a) => {
            a.expect(new Decimal("-12.34").abs().toString()).toBe("12.34");
            a.expect(new Decimal("12.34").abs().toString()).toBe("12.34");
            a.expect(Decimal.ZERO.abs().toString()).toBe("0");
        });
    });

    c.fn("neg", (t) => {
        t.it("negates non-zero values and keeps zero as 0", (a) => {
            a.expect(new Decimal("12.34").neg().toString()).toBe("-12.34");
            a.expect(new Decimal("-12.34").neg().toString()).toBe("12.34");
            a.expect(Decimal.ZERO.neg().toString()).toBe("0");
        });
    });

    c.fn("cmp", (t) => {
        t.it("satisfies total order axioms via verify.order", (a) => {
            const decGen = gen.map(gen.int(-10000, 10000), (n) => new Decimal(formatScaledBigInt(BigInt(n), 2)));
            verify.order(a, {
                gen: decGen,
                trials: 80,
                seed: 106,
                compare: (x, y) => x.cmp(y),
            });
            a.expect(new Decimal("1.5").cmp("1.50")).toBe(0);
            a.expect(new Decimal("-1").cmp(1)).toBe(-1);
            a.expect(new Decimal("2").cmp(1)).toBe(1);
        });
    });

    c.fn("equals", (t) => {
        t.it("compares numeric value regardless of trailing zeros", (a) => {
            a.expect(new Decimal("1.5").equals("1.500")).toBe(true);
            a.expect(new Decimal("1.5").equals(1.5)).toBe(true);
            a.expect(new Decimal("1.5").equals("1.51")).toBe(false);
        });
    });

    c.fn("round", (t) => {
        t.it("defaults to halfEven and supports explicit rounding modes and negative dp", (a) => {
            a.expect(new Decimal("2.5").round(0).toString()).toBe("2");
            a.expect(new Decimal("3.5").round(0).toString()).toBe("4");
            a.expect(new Decimal("2.5").round(0, "halfUp").toString()).toBe("3");
            a.expect(new Decimal("2.5").round(0, "down").toString()).toBe("2");
            a.expect(new Decimal("1234.56").round(-2).toString()).toBe("1200");
            a.expect(() => Decimal.ONE.round(1001)).toThrow(RangeError);
            a.expect(() => Decimal.ONE.round(-1001)).toThrow(RangeError);
            a.expect(() => Decimal.ONE.round(2, "halfUp\0")).toThrow(TypeError);
        });
    });

    c.fn("toFixed", (t) => {
        t.it("defaults to halfUp and formats exact decimal places", (a) => {
            a.expect(new Decimal("2.5").toFixed(0)).toBe("3");
            a.expect(new Decimal("2.5").toFixed(0, "halfEven")).toBe("2");
            a.expect(new Decimal("1.2").toFixed(4)).toBe("1.2000");
            a.expect(new Decimal("-0.001").toFixed(2)).toBe("-0.00");
            a.expect(() => Decimal.ONE.toFixed(2, "halfUp\0")).toThrow(TypeError);
        });
    });

    c.fn("toString", (t) => {
        t.it("roundtrips exact decimal strings", (a) => {
            const decGen = gen.map(gen.int(-500000, 500000), (n) => new Decimal(formatScaledBigInt(BigInt(n), 3)));
            verify.roundtrip(a, {
                gen: decGen,
                trials: 80,
                seed: 107,
                encode: (d) => d.toString(),
                decode: (s) => new Decimal(s),
                compare: (got, want) => got.equals(want),
            });
        });
    });

    c.fn("toJSON", (t) => {
        t.it("serializes as exact decimal string via JSON.stringify", (a) => {
            const d = new Decimal("123.456");
            a.expect(d.toJSON()).toBe("123.456");
            a.expect(JSON.stringify({ price: d })).toBe('{"price":"123.456"}');
        });
    });

    c.fn("toNumber", (t) => {
        t.it("converts to IEEE 754 number", (a) => {
            a.expect(new Decimal("3.25").toNumber()).toBe(3.25);
            a.expect(new Decimal("-0").toNumber()).toBe(0);
        });
    });

    c.fn("isZero", (t) => {
        t.it("distinguishes zero from non-zero", (a) => {
            a.expect(Decimal.ZERO.isZero()).toBe(true);
            a.expect(new Decimal("0.000").isZero()).toBe(true);
            a.expect(new Decimal("0.0001").isZero()).toBe(false);
            a.expect(Decimal.NEG_ONE.isZero()).toBe(false);
        });
    });

    c.fn("sign", (t) => {
        t.it("returns -1, 0, or 1", (a) => {
            a.expect(Decimal.NEG_ONE.sign()).toBe(-1);
            a.expect(Decimal.ZERO.sign()).toBe(0);
            a.expect(Decimal.ONE.sign()).toBe(1);
        });
    });

    c.fn("digits", (t) => {
        t.it("returns count of significant digits", (a) => {
            a.expect(Decimal.ZERO.digits()).toBe(0);
            a.expect(new Decimal("12345").digits()).toBe(5);
            a.expect(new Decimal("0.00123").digits()).toBe(3);
        });
    });
});

m.cls("Money", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs from integer minor units and upper-cases currency", (a) => {
            const usd = new Money(1999, "usd");
            a.expect(usd.amount()).toBe(1999);
            a.expect(usd.currency()).toBe("USD");
            a.expect(usd.toString()).toBe("19.99");

            const jpy = new Money(500, "JPY", { minorDigits: 0 });
            a.expect(jpy.toString()).toBe("500");

            const bhd = new Money(1234, "BHD", { minorDigits: 3 });
            a.expect(bhd.toString()).toBe("1.234");
        });

        t.it("rejects fractional minor units, bad currencies, and unknown opts", (a) => {
            a.expect(() => new Money(19.5, "USD")).toThrow(RangeError);
            a.expect(() => new Money(100, "US")).toThrow(RangeError);
            a.expect(() => new Money(100, "USD", { unknown: 1 })).toThrow(TypeError);
            verify.hostileArgs(a, (x) => new Money(x, "USD"));
        });
    });

    c.fn("fromString", (t) => {
        t.it("parses formatted amounts digit-by-digit and refuses sub-minor precision", (a) => {
            const m1 = Money.fromString("-1,234.56", "USD");
            a.expect(m1.amount()).toBe(-123456);
            a.expect(m1.toString()).toBe("-1234.56");

            const m2 = Money.fromString("1.500", "USD");
            a.expect(m2.amount()).toBe(150);

            a.expect(() => Money.fromString("1.005", "USD")).toThrow(RangeError);
            a.expect(() => Money.fromString("not-a-number", "USD")).toThrow();
        });
    });

    c.fn("fromDecimal", (t) => {
        t.it("roundtrips with toDecimal and refuses fractional minor units", (a) => {
            const moneyGen = gen.map(gen.int(-1000000, 1000000), (n) => new Money(n, "USD"));
            verify.roundtrip(a, {
                gen: moneyGen,
                trials: 80,
                seed: 201,
                encode: (val) => val.toDecimal(),
                decode: (dec) => Money.fromDecimal(dec, "USD"),
                compare: (got, want) => got.equals(want),
            });
            a.expect(() => Money.fromDecimal(new Decimal("1.005"), "USD")).toThrow(RangeError);
        });
    });

    c.fn("fromMinor", (t) => {
        t.it("accepts integer number, bigint, or whole-minor string and refuses fractions", (a) => {
            a.expect(Money.fromMinor(250, "EUR").toString()).toBe("2.50");
            a.expect(Money.fromMinor(250n, "EUR").toString()).toBe("2.50");
            a.expect(Money.fromMinor("250.0", "EUR").toString()).toBe("2.50");
            a.expect(() => Money.fromMinor("5.5", "EUR")).toThrow(RangeError);
        });
    });

    c.fn("add", (t) => {
        t.it("matches integer addition differentially and rejects currency mismatch", (a) => {
            verify.differential(a, {
                gen: decimalIntPairGen,
                trials: 80,
                seed: 202,
                impl: ([x, y]) => new Money(x, "USD").add(new Money(y, "USD")).amount(),
                oracle: ([x, y]) => x + y,
            });
            a.expect(() => new Money(100, "USD").add(new Money(100, "EUR"))).toThrow();
        });
    });

    c.fn("sub", (t) => {
        t.it("matches integer subtraction differentially and rejects currency mismatch", (a) => {
            verify.differential(a, {
                gen: decimalIntPairGen,
                trials: 80,
                seed: 203,
                impl: ([x, y]) => new Money(x, "USD").sub(new Money(y, "USD")).amount(),
                oracle: ([x, y]) => x - y,
            });
            a.expect(() => new Money(100, "USD").sub(new Money(100, "GBP"))).toThrow();
        });
    });

    c.fn("cmp", (t) => {
        t.it("satisfies total order axioms and rejects currency mismatch", (a) => {
            const moneyGen = gen.map(gen.int(-100000, 100000), (n) => new Money(n, "USD"));
            verify.order(a, {
                gen: moneyGen,
                trials: 80,
                seed: 204,
                compare: (x, y) => x.cmp(y),
            });
            a.expect(() => new Money(100, "USD").cmp(new Money(100, "EUR"))).toThrow();
        });
    });

    c.fn("equals", (t) => {
        t.it("checks both amount and currency", (a) => {
            a.expect(new Money(100, "USD").equals(new Money(100, "USD"))).toBe(true);
            a.expect(new Money(100, "USD").equals(new Money(101, "USD"))).toBe(false);
            a.expect(() => new Money(100, "USD").equals(new Money(100, "EUR"))).toThrow(TypeError);
        });
    });

    c.fn("mul", (t) => {
        t.it("scales by an integer and rejects fractional multipliers", (a) => {
            a.expect(new Money(1999, "USD").mul(3).amount()).toBe(5997);
            a.expect(new Money(1999, "USD").mul(-2).amount()).toBe(-3998);
            a.expect(() => new Money(100, "USD").mul(1.5)).toThrow(RangeError);
        });
    });

    c.fn("allocate", (t) => {
        t.it("conserves total minor units exactly across arbitrary shares", (a) => {
            const allocGen = gen.tuple(
                gen.int(-10000, 10000),
                gen.array(gen.int(1, 10), { min: 1, max: 7 }),
            );
            verify.differential(a, {
                gen: allocGen,
                trials: 80,
                seed: 205,
                impl: ([total, shares]) => {
                    const parts = new Money(total, "USD").allocate(shares);
                    let sum = 0;
                    for (const p of parts) sum += p.amount();
                    return sum;
                },
                oracle: ([total]) => total,
            });
            const split = new Money(100, "USD").allocate([1, 1, 1]);
            a.expect(split.map((x) => x.amount())).toEqual([34, 33, 33]);
            a.expect(() => new Money(100, "USD").allocate([])).toThrow(RangeError);
        });
    });

    c.fn("toString", (t) => {
        t.it("roundtrips with Money.fromString", (a) => {
            const moneyGen = gen.map(gen.int(-1000000, 1000000), (n) => new Money(n, "USD"));
            verify.roundtrip(a, {
                gen: moneyGen,
                trials: 80,
                seed: 206,
                encode: (v) => v.toString(),
                decode: (s) => Money.fromString(s, "USD"),
                compare: (got, want) => got.equals(want),
            });
        });
    });

    c.fn("toJSON", (t) => {
        t.it("serializes as decimal string", (a) => {
            const m1 = new Money(1999, "USD");
            a.expect(m1.toJSON()).toBe("19.99");
            a.expect(JSON.stringify(m1)).toBe('"19.99"');
        });
    });

    c.fn("amount", (t) => {
        t.it("returns integer minor units", (a) => {
            a.expect(new Money(-42, "USD").amount()).toBe(-42);
        });
    });

    c.fn("currency", (t) => {
        t.it("returns upper-cased 3-letter code", (a) => {
            a.expect(new Money(10, "eur").currency()).toBe("EUR");
        });
    });

    c.fn("format", (t) => {
        t.it("formats major currencies with symbol and others with code", (a) => {
            a.expect(new Money(1999, "USD").format()).toBe("$19.99");
            const chf = new Money(1999, "CHF").format();
            a.expect(chf).toContain("19.99");
            a.expect(chf).toContain("CHF");
        });
    });

    c.fn("toDecimal", (t) => {
        t.it("returns an exact Decimal instance", (a) => {
            const d = new Money(1999, "USD").toDecimal();
            a.expect(d).toBeInstanceOf(Decimal);
            a.expect(d.toString()).toBe("19.99");
        });
    });
});

m.fn("prototypeIntegrity", (t) => {
    t.it("does not pollute built-in prototypes across Decimal and Money operations", (a) => {
        verify.prototypeIntegrity(a, () => {
            const d = new Decimal("123.45").add("67.89").mul("2").div("3", { precision: 12 });
            d.sqrt().exp().ln().log10();
            const m1 = Money.fromString("100.00", "USD");
            m1.allocate([1, 2, 3]);
            m1.format();
        });
    });
});

m.run();

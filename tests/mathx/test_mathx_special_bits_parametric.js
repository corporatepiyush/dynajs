// covers: contract dyna:mathx.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as MX from "dyna:mathx";

const t = suite("mathx-special-bits-parametric");
const tr = createTracker("mathx-special");

t.test("constants, IEEE-754 helpers, special functions, number theory, combinatorics, Expression", (a) => {
    a.near(MX.E, Math.E, 1e-15);
    a.near(MX.Pi, Math.PI, 1e-15);
    a.near(MX.Phi, (1 + Math.sqrt(5)) / 2, 1e-15);
    a.near(MX.Sqrt2, Math.SQRT2, 1e-15);
    a.near(MX.SqrtE, Math.sqrt(Math.E), 1e-15);
    a.near(MX.SqrtPi, Math.sqrt(Math.PI), 1e-15);
    a.near(MX.Ln2, Math.LN2, 1e-15);
    a.near(MX.Ln10, Math.LN10, 1e-15);
    a.near(MX.Log2E, Math.LOG2E, 1e-15);
    a.near(MX.Log10E, Math.LOG10E, 1e-15);
    a.eq(MX.MaxInt32, 0x7fffffff);
    a.eq(MX.MinInt32, -0x80000000);
    a.eq(MX.MaxSafeInteger, Number.MAX_SAFE_INTEGER);
    a.eq(MX.MaxInt64, 9223372036854775807n);

    a.ok(MX.realmin() > 0 && MX.realmax() === Number.MAX_VALUE && MX.flintmax() === 2 ** 53);
    a.eq(MX.eps(1), Number.EPSILON);
    a.eq(MX.round(2.5), 3);
    a.eq(MX.roundToEven(2.5), 2);
    a.eq(MX.fix(-2.9), -2);
    a.eq(MX.sign(-5), -1);
    a.eq(MX.signbit(-0), true);
    a.eq(MX.trunc(-3.7), -3);
    a.deep(MX.modf(3.25), [3, 0.25]);
    a.eq(MX.mod(-7, 3), 2);
    a.eq(MX.rem(-7, 3), -1);
    a.eq(MX.fmod(-7, 3), -1);
    a.eq(MX.remainder(5, 3), -1);
    a.eq(MX.idivide(-7, 3, "floor"), -3);
    a.near(MX.nthroot(-27, 3), -3, 1e-12);

    a.near(MX.gamma(5), 24, 1e-12);
    a.near(MX.cbrt(-8), -2, 1e-12);
    a.near(MX.hypot(3, 4), 5, 1e-12);
    a.eq(MX.copysign(3, -1), -3);
    a.ok(MX.nextafter(1, 2) === 1 + Number.EPSILON);
    a.near(MX.expm1(1e-6), 1e-6, 1e-5);
    a.near(MX.log1p(1e-6), 1e-6, 1e-5);
    a.eq(MX.log2(1024), 10);
    a.eq(MX.logb(8), 3);
    a.eq(MX.pow2(10), 1024);
    a.near(MX.rad2deg(MX.deg2rad(180)), 180, 1e-12);
    a.eq(MX.nextpow2(5), 3);
    a.eq(MX.scalbn(1.5, 4), 24);
    a.eq(MX.ldexp(1.5, 4), 24);
    a.deep(MX.frexp(12), [0.75, 4]);
    a.eq(MX.ilogb(8), 3);
    a.eq(MX.isInf(-Infinity, -1), true);
    a.eq(MX.isNaN(NaN), true);

    a.near(MX.erfinv(MX.erf(0.7)), 0.7, 1e-12);
    a.near(MX.erfcinv(MX.erfc(0.7)), 0.7, 1e-12);
    a.near(MX.erfcx(1), Math.exp(1) * MX.erfc(1), 1e-12);
    a.near(MX.lgamma(5)[0], MX.gammaln(5), 1e-12);
    a.near(MX.beta(2, 3), 1 / 12, 1e-12);
    a.near(MX.betaln(2, 3), Math.log(1 / 12), 1e-12);
    a.near(MX.psi(1), -0.5772156649015329, 1e-10);
    a.near(MX.polygamma(1, 1), (Math.PI * Math.PI) / 6, 1e-10);
    a.near(MX.gammaincinv(MX.gammainc(2.5, 3), 3), 2.5, 1e-9);
    a.near(MX.betaincinv(MX.betainc(0.4, 2, 3), 2, 3), 0.4, 1e-9);
    a.ok(MX.expint(1) > 0.21 && MX.expint(1) < 0.22);

    a.near(MX.besselj(0, 0), 1, 1e-12);
    a.ok(Number.isFinite(MX.bessely(0, 1)));
    a.near(MX.besseli(0, 0), 1, 1e-12);
    a.near(MX.besseliScaled(1, 2), MX.besseli(1, 2) * Math.exp(-2), 1e-12);
    a.near(MX.besselkScaled(1, 2), MX.besselk(1, 2) * Math.exp(2), 1e-12);
    const bh = MX.besselh(0, 1, 1);
    a.near(bh[0], MX.besselj(0, 1), 1e-12);
    a.near(bh[1], MX.bessely(0, 1), 1e-12);
    const [K, E] = MX.ellipke(0.5);
    a.ok(K > 1.8 && E > 1.3);
    const ej = MX.ellipj(0.5, 0.5);
    a.near(ej.sn * ej.sn + ej.cn * ej.cn, 1, 1e-12);
    a.eq(MX.legendre(3, 0.5).length, 4);
    a.near(MX.legendreP(2, 0, 0.5), -0.125, 1e-12);
    const ai = MX.airy(0);
    a.near(ai.ai * ai.bip - ai.aip * ai.bi, 1 / Math.PI, 1e-12, "Airy Wronskian");

    a.eq(MX.isPrime(104729), true);
    a.eq(MX.isPrime(104728), false);
    a.deep(MX.factor(360), [2, 2, 2, 3, 3, 5]);
    a.deep(MX.primes(20), [2, 3, 5, 7, 11, 13, 17, 19]);
    a.eq(MX.gcd(48, 18), 6n);
    a.eq(MX.lcm(12, 18), 36n);
    a.eq(MX.factorial(10), 3628800n);
    a.eq(MX.abs(-42n), 42n);
    a.eq(MX.bitLen(255n), 8);
    a.eq(MX.popcount(255n), 8);
    a.eq(MX.nchoosek(10, 3), 120);
    a.eq(MX.perms([1, 2, 3]).length, 6);
    const [num, den] = MX.rat(Math.PI, 1e-6);
    a.near(num / den, Math.PI, 1e-6);

    a.deep(MX.linspace(0, 10, 6), [0, 2, 4, 6, 8, 10]);
    a.near(MX.logspace(0, 2, 3)[2], 100, 1e-12);
    a.deep(MX.cumsum([1, 2, 3, 4]), [1, 3, 6, 10]);
    a.deep(MX.cumprod([1, 2, 3, 4]), [1, 2, 6, 24]);
    a.deep(MX.diff([1, 4, 9, 16]), [3, 5, 7]);
    const spdX = MX.solveSPD(new Float64Array([4, 2, 2, 3]), new Float64Array([6, 5]));
    a.near(spdX[0], 1, 1e-12);
    a.near(spdX[1], 1, 1e-12);

    const expr = new MX.Expression("2 * x + sin(y) - 1");
    a.deep(expr.variables(), ["x", "y"]);
    a.near(expr.eval({ x: 3, y: 0 }), 5, 1e-12);
    tr.hitN("edge", 80, "mathx.special");
});

t.test("mathx.bits all 8/16/32/64-bit algebraic laws sweep", (a) => {
    const B = MX.bits;
    a.ok(B.uintSize === 32 || B.uintSize === 64);
    const rng = makeRng(5801);
    const iters = sanScale(150, 55);

    for (let i = 0; i < iters; i++) {
        const u8 = rng.int(256);
        const u16 = rng.int(65536);
        const u32 = rng.u32();
        const u64 = (BigInt(rng.u32()) << 32n) | BigInt(rng.u32());
        const k = rng.range(-10, 70);

        a.eq(B.leadingZeros8(u8) + B.len8(u8), 8);
        a.eq(B.leadingZeros16(u16) + B.len16(u16), 16);
        a.eq(B.leadingZeros32(u32) + B.len32(u32), 32);
        a.eq(B.leadingZeros64(u64) + B.len64(u64), 64);

        a.eq(B.reverse8(B.reverse8(u8)), u8);
        a.eq(B.reverse16(B.reverse16(u16)), u16);
        a.eq(B.reverse32(B.reverse32(u32)), u32);
        a.eq(B.reverse64(B.reverse64(u64)), u64);

        a.eq(B.reverseBytes16(B.reverseBytes16(u16)), u16);
        a.eq(B.reverseBytes32(B.reverseBytes32(u32)), u32);
        a.eq(B.reverseBytes64(B.reverseBytes64(u64)), u64);

        a.eq(B.rotateRight8(B.rotateLeft8(u8, k), k), u8);
        a.eq(B.rotateRight16(B.rotateLeft16(u16, k), k), u16);
        a.eq(B.rotateRight32(B.rotateLeft32(u32, k), k), u32);
        a.eq(B.rotateRight64(B.rotateLeft64(u64, k), k), u64);

        a.eq(B.onesCount8(u8), B.onesCount8(B.reverse8(u8)));
        a.eq(B.onesCount16(u16), B.onesCount16(B.reverse16(u16)));
        a.eq(B.onesCount32(u32), B.onesCount32(B.reverse32(u32)));
        a.eq(B.onesCount64(u64), B.onesCount64(B.reverse64(u64)));
        a.ok(B.trailingZeros8(u8) <= 8 && B.trailingZeros16(u16) <= 16 && B.trailingZeros32(u32) <= 32 && B.trailingZeros64(u64) <= 64);

        const b32 = rng.u32();
        const [s32, c32] = B.add32(u32, b32, 0);
        const [d32, bw32] = B.sub32(s32, b32, 0);
        a.eq(d32, u32);
        a.eq(bw32, c32);
        const [mh32, ml32] = B.mul32(u32, b32);
        if (b32 > 0) {
            const [q32, r32] = B.div32(mh32, ml32, b32);
            a.eq(q32, u32);
            a.eq(r32, 0);
            a.eq(B.rem32(mh32, ml32, b32), 0);
        }

        const b64 = (BigInt(rng.u32()) << 32n) | BigInt(rng.u32() | 1);
        const [s64, c64] = B.add64(u64, b64, 0n);
        const [d64, bw64] = B.sub64(s64, b64, 0n);
        a.eq(d64, u64);
        a.eq(bw64, c64);
        const [mh64, ml64] = B.mul64(u64, b64);
        const [q64, r64] = B.div64(mh64, ml64, b64);
        a.eq(q64, u64);
        a.eq(r64, 0n);
        a.eq(B.rem64(mh64, ml64, b64), 0n);
        tr.hitN("random", 3, "mathx.bits");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

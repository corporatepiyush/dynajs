// covers: contract dyna:mathx.* -- function-level spec for mathx scalar, bits, stats, signal, geo, NDArray, linalg, opt
import { describeModule, gen, verify } from "dyna:test";
import * as M from "dyna:mathx";

const m = describeModule("dyna:mathx");

function close(a, b, rtol = 1e-9, atol = 1e-9) {
    if (Number.isNaN(a) && Number.isNaN(b)) return true;
    if (a === b) return true;
    return Math.abs(a - b) <= atol + rtol * Math.max(Math.abs(a), Math.abs(b));
}

function matMaxDiff(a, b) {
    const aa = a.toTypedArray();
    const bb = b.toTypedArray();
    let best = 0;
    for (let i = 0; i < aa.length; i++) {
        const d = Math.abs(aa[i] - bb[i]);
        if (d > best) best = d;
    }
    return best;
}

m.fn("constants_and_float_limits", (t) => {
    t.it("exposes accurate mathematical constants and IEEE 754 float limits", (a) => {
        a.expect(M.E).toBeCloseTo(Math.E, 15);
        a.expect(M.Pi).toBeCloseTo(Math.PI, 15);
        a.expect(M.Phi).toBeCloseTo((1 + Math.sqrt(5)) / 2, 15);
        a.expect(M.Sqrt2).toBeCloseTo(Math.SQRT2, 15);
        a.expect(M.SqrtE).toBeCloseTo(Math.sqrt(Math.E), 15);
        a.expect(M.SqrtPi).toBeCloseTo(Math.sqrt(Math.PI), 15);
        a.expect(M.Ln2).toBeCloseTo(Math.LN2, 15);
        a.expect(M.Ln10).toBeCloseTo(Math.LN10, 15);
        a.expect(M.Log2E).toBeCloseTo(Math.LOG2E, 15);
        a.expect(M.Log10E).toBeCloseTo(Math.LOG10E, 15);
        a.expect(M.MaxInt32).toBe(2147483647);
        a.expect(M.MinInt32).toBe(-2147483648);
        a.expect(M.MaxSafeInteger).toBe(Number.MAX_SAFE_INTEGER);
        a.expect(M.MaxInt64).toBe(9223372036854775807n);

        a.expect(M.realmin()).toBeCloseTo(2.2250738585072014e-308, 12);
        a.expect(M.realmax()).toBe(Number.MAX_VALUE);
        a.expect(M.flintmax()).toBe(9007199254740992);
        a.expect(M.eps()).toBe(Number.EPSILON);
        a.expect(M.eps(2)).toBe(2 * Number.EPSILON);
    });
});

m.fn("rounding_and_remainder", (t) => {
    t.it("covers round, roundToEven, fix, sign, signbit, trunc, modf, mod, rem, fmod, remainder, idivide, nthroot", (a) => {
        a.expect(M.round(2.5)).toBe(3);
        a.expect(M.round(-2.5)).toBe(-3);
        a.expect(M.roundToEven(2.5)).toBe(2);
        a.expect(M.roundToEven(3.5)).toBe(4);
        a.expect(M.fix(-2.9)).toBe(-2);
        a.expect(M.trunc(-2.9)).toBe(-2);
        a.expect(M.sign(-5)).toBe(-1);
        a.expect(M.sign(5)).toBe(1);
        a.expect(M.sign(NaN)).toBeNaN();
        a.expect(M.signbit(-0)).toBe(true);
        a.expect(M.signbit(0)).toBe(false);
        a.expect(M.modf(3.75)).toEqual([3, 0.75]);

        a.expect(M.mod(-7, 3)).toBe(2);
        a.expect(M.mod(5, 0)).toBe(5);
        a.expect(M.rem(-7, 3)).toBe(-1);
        a.expect(M.fmod(-7, 3)).toBe(-1);
        a.expect(M.remainder(5, 3)).toBe(-1);

        a.expect(M.idivide(-7, 2, "fix")).toBe(-3);
        a.expect(M.idivide(-7, 2, "floor")).toBe(-4);
        a.expect(M.idivide(-7, 2, "ceil")).toBe(-3);
        a.expect(M.idivide(-7, 2, "round")).toBe(-4);
        a.expect(M.nthroot(-27, 3)).toBeCloseTo(-3, 12);
    });
});

m.fn("elementary_and_float_ops", (t) => {
    t.it("covers gamma, cbrt, hypot, copysign, nextafter, expm1, log1p, log2, logb, pow2, deg2rad, rad2deg, nextpow2, scalbn, ldexp, frexp, ilogb, isInf, isNaN", (a) => {
        a.expect(M.gamma(5)).toBeCloseTo(24, 12);
        a.expect(M.cbrt(-8)).toBeCloseTo(-2, 12);
        a.expect(M.hypot(3, 4)).toBeCloseTo(5, 12);
        a.expect(M.copysign(3, -1)).toBe(-3);
        a.expect(M.nextafter(1, 2)).toBe(1 + Number.EPSILON);
        a.expect(M.expm1(1e-10)).toBeCloseTo(1e-10, 15);
        a.expect(M.log1p(1e-10)).toBeCloseTo(1e-10, 15);
        a.expect(M.log2(8)).toBe(3);
        a.expect(M.logb(8)).toBe(3);
        a.expect(M.pow2(10)).toBe(1024);
        a.expect(M.deg2rad(180)).toBeCloseTo(Math.PI, 15);
        a.expect(M.rad2deg(Math.PI)).toBeCloseTo(180, 12);
        a.expect(M.nextpow2(0)).toBe(0);
        a.expect(M.nextpow2(9)).toBe(4);
        a.expect(M.scalbn(1.5, 3)).toBe(12);
        a.expect(M.ldexp(0.75, 4)).toBe(12);
        const [fr, ex] = M.frexp(12);
        a.expect(fr).toBe(0.75);
        a.expect(ex).toBe(4);
        a.expect(M.ilogb(12)).toBe(3);
        a.expect(M.isInf(Infinity, 1)).toBe(true);
        a.expect(M.isInf(-Infinity, 1)).toBe(false);
        a.expect(M.isInf(-Infinity, -1)).toBe(true);
        a.expect(M.isNaN(NaN)).toBe(true);
        a.expect(M.isNaN(1)).toBe(false);
    });
});

m.fn("special_functions", (t) => {
    t.it("satisfies mathematical identities for erf/erfc/erfinv/erfcinv/erfcx, gamma/beta/psi/polygamma/gammainc/betainc/expint", (a) => {
        verify.differential(a, {
            gen: gen.float(-2.5, 2.5),
            trials: 40,
            seed: 601,
            impl: (x) => M.erfinv(M.erf(x)),
            oracle: (x) => x,
            compare: (got, want) => close(got, want, 1e-11, 1e-11),
        });
        a.expect(M.erf(0.5) + M.erfc(0.5)).toBeCloseTo(1, 14);
        a.expect(M.erfcinv(M.erfc(1.2))).toBeCloseTo(1.2, 12);
        a.expect(M.erfcx(1)).toBeCloseTo(Math.exp(1) * M.erfc(1), 12);

        const [lg, sgn] = M.lgamma(5);
        a.expect(lg).toBeCloseTo(Math.log(24), 12);
        a.expect(sgn).toBe(1);
        a.expect(M.gammaln(5)).toBeCloseTo(Math.log(24), 12);
        a.expect(M.beta(2, 3)).toBeCloseTo(1 / 12, 12);
        a.expect(M.betaln(2, 3)).toBeCloseTo(Math.log(1 / 12), 12);
        a.expect(M.psi(1)).toBeCloseTo(-0.5772156649015329, 12);
        a.expect(M.polygamma(1, 1)).toBeCloseTo((Math.PI * Math.PI) / 6, 12);

        const gi = M.gammainc(2.5, 3);
        const giUp = M.gammainc(2.5, 3, "upper");
        a.expect(gi + giUp).toBeCloseTo(1, 13);
        a.expect(M.gammaincinv(gi, 3)).toBeCloseTo(2.5, 10);

        const bi = M.betainc(0.4, 2, 3);
        a.expect(M.betaincinv(bi, 2, 3)).toBeCloseTo(0.4, 10);
        a.expect(M.expint(1)).toBeCloseTo(0.21938393439552027, 12);
    });

    t.it("satisfies Wronskian and identities for Bessel, elliptic, Legendre, and Airy functions", (a) => {
        const x = 2.5;
        const wronskian = M.besselj(1, x) * M.bessely(0, x) - M.besselj(0, x) * M.bessely(1, x);
        a.expect(wronskian).toBeCloseTo(2 / (Math.PI * x), 11);

        const [hRe, hIm] = M.besselh(0, x, 1);
        a.expect(hRe).toBeCloseTo(M.besselj(0, x), 12);
        a.expect(hIm).toBeCloseTo(M.bessely(0, x), 12);
        const [, h2Im] = M.besselh(0, x, 2);
        a.expect(h2Im).toBeCloseTo(-M.bessely(0, x), 12);

        a.expect(M.besseliScaled(2.5, 3)).toBeCloseTo(M.besseli(2.5, 3) * Math.exp(-3), 12);
        a.expect(M.besselkScaled(2.5, 3)).toBeCloseTo(M.besselk(2.5, 3) * Math.exp(3), 12);

        const [K, E] = M.ellipke(0);
        a.expect(K).toBeCloseTo(Math.PI / 2, 14);
        a.expect(E).toBeCloseTo(Math.PI / 2, 14);

        const ej = M.ellipj(0.7, 0.5);
        a.expect(ej.sn * ej.sn + ej.cn * ej.cn).toBeCloseTo(1, 13);
        a.expect(ej.dn * ej.dn + 0.5 * ej.sn * ej.sn).toBeCloseTo(1, 13);

        const leg = M.legendre(2, 0.5);
        a.expect(leg).toHaveLength(3);
        a.expect(leg[0]).toBeCloseTo(M.legendreP(2, 0, 0.5), 14);
        a.expect(M.legendreP(2, 0, 0.5)).toBeCloseTo(0.5 * (3 * 0.25 - 1), 14);

        const ai = M.airy(1.5);
        const airyWronskian = ai.ai * ai.bip - ai.aip * ai.bi;
        a.expect(airyWronskian).toBeCloseTo(1 / Math.PI, 12);
    });
});

m.fn("number_theory_and_combinatorics", (t) => {
    t.it("covers isPrime, factor, primes, gcd, lcm, factorial, abs, bitLen, popcount, nchoosek, perms, rat, linspace, logspace, cumsum, cumprod, diff, solveSPD", (a) => {
        a.expect(M.isPrime(104729)).toBe(true);
        a.expect(M.isPrime(104730)).toBe(false);
        a.expect(M.factor(360)).toEqual([2, 2, 2, 3, 3, 5]);
        a.expect(M.factor(1)).toEqual([]);
        a.expect(M.primes(20)).toEqual([2, 3, 5, 7, 11, 13, 17, 19]);

        a.expect(M.gcd(48, 18)).toBe(6n);
        a.expect(M.lcm(12n, 18n)).toBe(36n);
        a.expect(M.factorial(10)).toBe(3628800n);
        a.expect(M.abs(-42n)).toBe(42n);
        a.expect(M.bitLen(0n)).toBe(0);
        a.expect(M.bitLen(255n)).toBe(8);
        a.expect(M.popcount(0b101101n)).toBe(4);

        a.expect(M.nchoosek(10, 3)).toBe(120);
        a.expect(M.perms([1, 2, 3])).toHaveLength(6);
        const [num, den] = M.rat(Math.PI, 1e-6);
        a.expect(num / den).toBeCloseTo(Math.PI, 6);

        a.expect(M.linspace(0, 1, 5)).toBeAllClose([0, 0.25, 0.5, 0.75, 1], 1e-12, 1e-12);
        a.expect(M.logspace(0, 2, 3)).toBeAllClose([1, 10, 100], 1e-12, 1e-12);
        a.expect(M.cumsum([1, 2, 3, 4])).toEqual([1, 3, 6, 10]);
        a.expect(M.cumprod([1, 2, 3, 4])).toEqual([1, 2, 6, 24]);
        a.expect(M.diff([1, 4, 9, 16])).toEqual([3, 5, 7]);

        const A = new Float64Array([4, 1, 1, 3]);
        const b = new Float64Array([1, 2]);
        const x = M.solveSPD(A, b);
        a.expect(4 * x[0] + x[1]).toBeCloseTo(1, 12);
        a.expect(x[0] + 3 * x[1]).toBeCloseTo(2, 12);
    });
});

m.fn("bits", (t) => {
    t.it("covers all 8/16/32/64-bit counting, reversal, rotation, and widening arithmetic ops", (a) => {
        const B = M.bits;
        a.expect(B.uintSize === 32 || B.uintSize === 64).toBe(true);
        a.expect(B.leadingZeros8(1)).toBe(7);
        a.expect(B.leadingZeros16(1)).toBe(15);
        a.expect(B.leadingZeros32(1)).toBe(31);
        a.expect(B.leadingZeros64(1n)).toBe(63);
        a.expect(B.trailingZeros8(8)).toBe(3);
        a.expect(B.trailingZeros16(16)).toBe(4);
        a.expect(B.trailingZeros32(32)).toBe(5);
        a.expect(B.trailingZeros64(64n)).toBe(6);
        a.expect(B.onesCount8(0xaa)).toBe(4);
        a.expect(B.onesCount16(0x0f0f)).toBe(8);
        a.expect(B.onesCount32(0x12345678)).toBe(13);
        a.expect(B.onesCount64(0xff00ff00n)).toBe(16);
        a.expect(B.len8(0x10)).toBe(5);
        a.expect(B.len16(0x100)).toBe(9);
        a.expect(B.len32(0x10000)).toBe(17);
        a.expect(B.len64(0x100000000n)).toBe(33);

        a.expect(B.reverse8(0b10000001)).toBe(0b10000001);
        a.expect(B.reverse16(0x0001)).toBe(0x8000);
        a.expect(B.reverse32(1)).toBe(0x80000000);
        a.expect(B.reverse64(1n)).toBe(1n << 63n);
        a.expect(B.reverseBytes16(0x1234)).toBe(0x3412);
        a.expect(B.reverseBytes32(0x12345678)).toBe(0x78563412);
        a.expect(B.reverseBytes64(0x0102030405060708n)).toBe(0x0807060504030201n);

        a.expect(B.rotateLeft8(0x81, 1)).toBe(0x03);
        a.expect(B.rotateRight8(0x03, 1)).toBe(0x81);
        a.expect(B.rotateLeft16(0x8001, 1)).toBe(0x0003);
        a.expect(B.rotateRight16(0x0003, 1)).toBe(0x8001);
        a.expect(B.rotateLeft32(0x80000001, 1)).toBe(0x00000003);
        a.expect(B.rotateRight32(0x00000003, 1)).toBe(0x80000001);
        a.expect(B.rotateLeft64(1n, 4)).toBe(16n);
        a.expect(B.rotateRight64(16n, 4)).toBe(1n);

        a.expect(B.add32(0xffffffff, 1, 0)).toEqual([0, 1]);
        a.expect(B.sub32(0, 1, 0)).toEqual([0xffffffff, 1]);
        a.expect(B.mul32(0x10000, 0x10000)).toEqual([1, 0]);
        a.expect(B.div32(0, 17, 5)).toEqual([3, 2]);
        a.expect(B.rem32(0, 17, 5)).toBe(2);

        a.expect(B.add64((1n << 64n) - 1n, 1n, 0n)).toEqual([0n, 1n]);
        a.expect(B.sub64(0n, 1n, 0n)).toEqual([(1n << 64n) - 1n, 1n]);
        a.expect(B.mul64(1n << 32n, 1n << 32n)).toEqual([1n, 0n]);
        a.expect(B.div64(0n, 17n, 5n)).toEqual([3n, 2n]);
        a.expect(B.rem64(0n, 17n, 5n)).toBe(2n);
    });
});

m.fn("stats", (t) => {
    t.it("covers reductions, distributions, hypothesis tests, and async bootstrap", async (a) => {
        const S = M.stats;
        const xs = new Float64Array([1, 2, 3, 4, 5]);
        const ys = new Float64Array([2, 4, 5, 8, 11]);
        a.expect(S.sum(xs)).toBe(15);
        a.expect(S.mean(xs)).toBe(3);
        a.expect(S.variance(xs)).toBeCloseTo(2.5, 12);
        a.expect(S.variance(xs, { pop: true })).toBeCloseTo(2, 12);
        a.expect(S.stddev(xs, { pop: true })).toBeCloseTo(Math.SQRT2, 12);
        a.expect(S.median(xs)).toBe(3);
        a.expect(S.quantile(xs, 0.25)).toBe(2);
        a.expect(S.min(xs)).toBe(1);
        a.expect(S.max(xs)).toBe(5);
        a.expect(S.cov(xs, ys)).toBeCloseTo(5.5, 12);
        a.expect(S.corr(xs, ys)).toBeBetween(0.95, 1);

        a.expect(S.normPdf(0)).toBeCloseTo(1 / Math.sqrt(2 * Math.PI), 12);
        a.expect(S.normCdf(0)).toBeCloseTo(0.5, 12);
        a.expect(S.normSf(1.96) + S.normCdf(1.96)).toBeCloseTo(1, 14);
        a.expect(S.normPpf(S.normCdf(1.23))).toBeCloseTo(1.23, 12);
        a.expect(S.normCdf([0, 1])).toBeInstanceOf(Float64Array);

        a.expect(S.tPdf(0, 10)).toBeGreaterThan(0);
        a.expect(S.tCdf(0, 10)).toBeCloseTo(0.5, 12);
        a.expect(S.tSf(2, 10) + S.tCdf(2, 10)).toBeCloseTo(1, 13);
        a.expect(S.tPpf(S.tCdf(1.5, 10), 10)).toBeCloseTo(1.5, 9);

        a.expect(S.chi2Pdf(2, 4)).toBeGreaterThan(0);
        a.expect(S.chi2Cdf(3, 4) + S.chi2Sf(3, 4)).toBeCloseTo(1, 13);
        a.expect(S.chi2Ppf(S.chi2Cdf(3, 4), 4)).toBeCloseTo(3, 9);

        a.expect(S.fCdf(2, 5, 10) + S.fSf(2, 5, 10)).toBeCloseTo(1, 13);
        a.expect(S.fPpf(S.fCdf(2, 5, 10), 5, 10)).toBeCloseTo(2, 8);

        a.expect(S.binomPmf(2, 4, 0.5)).toBeCloseTo(0.375, 12);
        a.expect(S.binomCdf(2, 4, 0.5) + S.binomSf(2, 4, 0.5)).toBeCloseTo(1, 13);
        a.expect(S.poissonPmf(0, 2)).toBeCloseTo(Math.exp(-2), 12);
        a.expect(S.poissonCdf(2, 2) + S.poissonSf(2, 2)).toBeCloseTo(1, 13);
        a.expect(S.kolmogorovSf(1.36)).toBeBetween(0.04, 0.06);

        const t1 = S.ttest1samp([10, 11, 12, 13, 14], 12);
        a.expect(t1.statistic).toBeCloseTo(0, 12);
        a.expect(t1.pvalue).toBeCloseTo(1, 12);
        a.expect(t1.df).toBe(4);

        const ti = S.ttestInd([1, 2, 3, 4], [5, 6, 7, 8], { equalVar: false });
        a.expect(ti.pvalue).toBeLessThan(0.05);

        const tr = S.ttestRel([1, 2, 3, 4], [2, 3, 4, 5]);
        a.expect(tr.df).toBe(3);

        const pz = S.proportionsZTest(50, 100, 20, 100);
        a.expect(pz.pvalue).toBeLessThan(0.01);

        const mwu = S.mannWhitneyU([1, 2, 3, 4], [5, 6, 7, 8], { method: "exact" });
        a.expect(mwu.statistic).toBe(0);
        a.expect(mwu.pvalue).toBeLessThan(0.05);

        const ks = S.ks2Samp([1, 2, 3, 4], [10, 11, 12, 13], { method: "auto" });
        a.expect(ks.statistic).toBeCloseTo(1, 12);

        a.expect(S.pearson(xs, ys).statistic).toBeCloseTo(S.corr(xs, ys), 12);
        a.expect(S.spearman(xs, ys).statistic).toBeCloseTo(1, 12);

        const cs = S.chiSquare([10, 10, 10, 10]);
        a.expect(cs.statistic).toBeCloseTo(0, 12);
        a.expect(cs.df).toBe(3);

        const ct = S.chi2Contingency([[10, 20], [20, 40]], { correction: false });
        a.expect(ct.statistic).toBeCloseTo(0, 12);
        a.expect(ct.expected).toHaveLength(2);

        a.expect(S.rankData([30, 10, 20, 10], { method: "average" })).toBeAllClose([4, 1.5, 3, 1.5], 1e-12, 1e-12);
        a.expect(S.pAdjust([0.01, 0.04, 0.03, 0.2], "bh")).toHaveLength(4);
        a.expect(S.pAdjust([0.01, 0.04], "bonferroni")).toBeAllClose([0.02, 0.08], 1e-12, 1e-12);

        a.expect(S.psi([1, 2, 3, 4, 5, 6, 7, 8, 9, 10], [1, 2, 3, 4, 5, 6, 7, 8, 9, 10], { bins: 5 })).toBeCloseTo(0, 12);
        a.expect(S.psiCounts([10, 20, 30], [10, 20, 30])).toBeCloseTo(0, 12);

        const bs = await S.bootstrap([1, 2, 3, 4, 5, 6], {
            b: [2, 3, 4, 5, 6, 7],
            statistic: "mean",
            compare: "diff",
            resamples: 200,
            level: 0.9,
            seed: 42,
        });
        a.expect(bs.estimate).toBeCloseTo(-1, 12);
        a.expect(bs.low).toBeLessThanOrEqual(bs.high);
    });
});

m.fn("signal", (t) => {
    t.it("satisfies IFFT(FFT(x)) == x and IRFFT(RFFT(x)) == x across power-of-2, composite, and prime lengths", (a) => {
        const Sig = M.signal;
        for (const n of [8, 12, 13, 30]) {
            const re = Float64Array.from({ length: n }, (_, i) => Math.sin(i * 0.7) + 0.3 * i);
            const im = Float64Array.from({ length: n }, (_, i) => Math.cos(i * 0.4));
            const fwd = Sig.fft(re, im);
            const inv = Sig.ifft(fwd.re, fwd.im);
            a.expect(inv.re).toBeAllClose(re, 1e-10, 1e-10);
            a.expect(inv.im).toBeAllClose(im, 1e-10, 1e-10);

            const rf = Sig.rfft(re);
            const irf = Sig.irfft(rf.re, rf.im, n);
            a.expect(irf).toBeAllClose(re, 1e-10, 1e-10);

            const gz = Sig.goertzel(re, 2, n);
            const realFft = Sig.fft(re);
            a.expect(gz.re).toBeCloseTo(realFft.re[2], 10);
            a.expect(gz.im).toBeCloseTo(realFft.im[2], 10);
        }
        a.expect(Sig.fftfreq(4, 1)).toBeAllClose([0, 0.25, -0.5, -0.25], 1e-12, 1e-12);
        a.expect(Sig.rfftfreq(4, 1)).toBeAllClose([0, 0.25, 0.5], 1e-12, 1e-12);
    });

    t.it("covers windows, FIR/IIR/biquad/butterworth filters, freqz, convolve, correlate, welch, hilbert, and bls", (a) => {
        const Sig = M.signal;
        for (const w of ["boxcar", "hann", "hamming", "blackman", "bartlett"]) {
            a.expect(Sig.getWindow(w, 16, { sym: true })).toHaveLength(16);
        }
        const beta = Sig.kaiserBeta(60);
        a.expect(beta).toBeGreaterThan(5);
        a.expect(Sig.getWindow("kaiser", 16, { beta })).toHaveLength(16);
        const ko = Sig.kaiserOrd(60, 0.1);
        a.expect(ko.numtaps).toBeGreaterThan(10);

        const fir = Sig.firwin(15, 0.3, { window: "hamming", passZero: true, scale: true });
        a.expect(fir).toHaveLength(15);
        const yFir = Sig.lfilter(fir, [1], [1, 0, 0, 0, 0]);
        a.expect(yFir).toBeAllClose(fir.subarray(0, 5), 1e-12, 1e-12);

        for (const bt of ["lowpass", "highpass", "bandpass", "notch", "allpass", "peaking", "lowshelf", "highshelf"]) {
            const bq = Sig.biquad(bt, 0.25, { q: 1.0, fs: 2, gainDb: 3 });
            a.expect(bq).toHaveLength(6);
        }
        const sos = Sig.butter(4, 0.25, { btype: "lowpass", fs: 2 });
        a.expect(sos).toHaveLength(12);
        const ySos = Sig.sosfilt(sos, new Float64Array(32).fill(1));
        a.expect(ySos).toHaveLength(32);

        const fz = Sig.freqz(fir, [1], { n: 64, fs: 2 });
        a.expect(fz.w).toHaveLength(64);
        const sfz = Sig.sosfreqz(sos, { n: 64, fs: 2 });
        a.expect(sfz.re).toHaveLength(64);

        a.expect(Sig.convolve([1, 2, 3], [0, 1, 0.5], "full")).toBeAllClose([0, 1, 2.5, 4, 1.5], 1e-12, 1e-12);
        a.expect(Sig.correlate([1, 2, 3], [0, 1, 0.5], "valid")).toBeAllClose([3.5], 1e-12, 1e-12);

        const tone = Float64Array.from({ length: 256 }, (_, i) => Math.sin((2 * Math.PI * 16 * i) / 256));
        const psd = Sig.welch(tone, { fs: 256, nperseg: 128, scaling: "spectrum" });
        a.expect(psd.f.length).toBe(psd.pxx.length);

        const h = Sig.hilbert(tone);
        a.expect(h.re).toBeAllClose(tone, 1e-10, 1e-10);
        a.expect(Math.hypot(h.re[64], h.im[64])).toBeCloseTo(1, 1);

        const tObs = Float64Array.from({ length: 200 }, (_, i) => i * 0.1);
        const yObs = Float64Array.from(tObs, (tv) => ((tv % 4.0) < 0.4 ? -1.0 : 0.0));
        const blsRes = Sig.bls(tObs, yObs, [2.0, 4.0, 5.0], [0.4], { bins: 40, minPoints: 5 });
        a.expect(blsRes.best.period).toBe(4.0);
        a.expect(blsRes.best.depth).toBeGreaterThan(0.5);
    });
});

m.fn("geo", (t) => {
    t.it("covers haversine, haversineWithin, bearing, midpoint, destination, crossTrack, vincenty/Direct, geohash, pointInPolygon, polygonArea", (a) => {
        const G = M.geo;
        const d = G.haversine(0, 0, 0, 1);
        a.expect(d).toBeCloseTo(111195, -2);
        const ds = G.haversine(0, 0, [0, 0], [0, 1]);
        a.expect(ds[0]).toBe(0);
        a.expect(ds[1]).toBeCloseTo(d, 6);

        const within = G.haversineWithin([0, 0, 10], [0, 0.5, 10], { lat: 0, lon: 0 }, 60000);
        a.expect(Array.from(within.indices)).toEqual([0, 1]);

        a.expect(G.bearing(0, 0, 1, 0)).toBeCloseTo(0, 10);
        a.expect(G.bearing(0, 0, 0, 1)).toBeCloseTo(90, 10);

        const mid = G.midpoint(0, 0, 0, 10);
        a.expect(mid.lat).toBeCloseTo(0, 10);
        a.expect(mid.lon).toBeCloseTo(5, 10);

        const dest = G.destination(0, 0, 90, d);
        a.expect(dest.lat).toBeCloseTo(0, 6);
        a.expect(dest.lon).toBeCloseTo(1, 6);

        const ct = G.crossTrack(0.1, 0.5, 0, 0, 0, 1);
        a.expect(ct.crossTrack).toBeLessThan(0);
        a.expect(ct.alongTrack).toBeGreaterThan(0);

        const v = G.vincenty(37.7749, -122.4194, 40.7128, -74.006);
        const vd = G.vincentyDirect(37.7749, -122.4194, v.azimuth1, v.distance);
        a.expect(vd.lat).toBeCloseTo(40.7128, 4);
        a.expect(vd.lon).toBeCloseTo(-74.006, 4);

        const gh = G.geohashEncode(37.7749, -122.4194, 7);
        a.expect(gh).toHaveLength(7);
        const dec = G.geohashDecode(gh);
        a.expect(dec.lat).toBeCloseTo(37.7749, 2);
        a.expect(dec.lon).toBeCloseTo(-122.4194, 2);
        const nb = G.geohashNeighbors(gh);
        a.expect(nb.n).toHaveLength(7);
        a.expect(nb.e).toHaveLength(7);

        const rLat = [0, 0, 10, 10];
        const rLon = [0, 10, 10, 0];
        a.expect(G.pointInPolygon(5, 5, rLat, rLon)).toBe(true);
        a.expect(G.pointInPolygon(20, 20, rLat, rLon)).toBe(false);
        a.expect(Array.from(G.pointInPolygon([5, 20], [5, 20], rLat, rLon))).toEqual([1, 0]);
        a.expect(G.polygonArea(rLat, rLon)).toBeGreaterThan(1e12);
    });
});

m.cls("NDArray", (c) => {
    c.fn("construction_and_views", (t) => {
        t.it("covers constructor, static makers, properties, get/set, slice, transpose, reshape, broadcastTo, expandDims, squeeze, contiguous, copy, astype, fill, assign, toArray, toTypedArray, toString", (a) => {
            const N = M.NDArray;
            a.expect(M.linalg.NDArray).toBe(N);

            const direct = new N(new Float64Array([1, 2, 3, 4]), [2, 2]);
            a.expect(direct.shape).toEqual([2, 2]);
            a.expect(direct.data).toBeInstanceOf(Float64Array);
            a.expect(Array.from(direct.data)).toEqual([1, 2, 3, 4]);

            const z = N.zeros([2, 3], "float64");
            a.expect(z.dtype).toBe("float64");
            a.expect(z.ndim).toBe(2);
            a.expect(z.size).toBe(6);
            a.expect(z.shape).toEqual([2, 3]);
            a.expect(z.strides).toEqual([3, 1]);
            a.expect(z.offset).toBe(0);
            a.expect(z.isContiguous).toBe(true);
            a.expect(z.toString()).toBe("NDArray(float64, [2, 3])");

            const o = N.ones([2, 2], "float32");
            a.expect(o.toArray()).toEqual([[1, 1], [1, 1]]);
            const f = N.full([2, 2], 7, "int32");
            a.expect(f.toArray()).toEqual([[7, 7], [7, 7]]);
            const eye = N.eye(3);
            a.expect(eye.get(1, 1)).toBe(1);
            a.expect(eye.get(0, 2)).toBe(0);

            const ar = N.arange(0, 6, 1).reshape(2, 3);
            a.expect(ar.toArray()).toEqual([[0, 1, 2], [3, 4, 5]]);
            a.expect(ar.T.shape).toEqual([3, 2]);
            a.expect(ar.T.isContiguous).toBe(false);
            a.expect(ar.T.contiguous().isContiguous).toBe(true);

            const sl = ar.slice(null, "1:3");
            a.expect(sl.toArray()).toEqual([[1, 2], [4, 5]]);
            sl.set(0, 0, 99);
            a.expect(ar.get(0, 1)).toBe(99);

            const cp = ar.copy();
            cp.fill(5);
            a.expect(ar.get(0, 1)).toBe(99);
            a.expect(cp.toArray()).toEqual([[5, 5, 5], [5, 5, 5]]);

            const exp = N.from([1, 2, 3]).expandDims(0);
            a.expect(exp.shape).toEqual([1, 3]);
            const bc = exp.broadcastTo([2, 3]);
            a.expect(bc.toArray()).toEqual([[1, 2, 3], [1, 2, 3]]);
            a.expect(exp.squeeze(0).shape).toEqual([3]);

            const dst = N.zeros([2, 3]);
            dst.assign(bc);
            a.expect(dst.toArray()).toEqual([[1, 2, 3], [1, 2, 3]]);
            a.expect(dst.astype("int32").toTypedArray()).toBeInstanceOf(Int32Array);
            a.expect(ar.transpose([1, 0]).shape).toEqual([3, 2]);
        });
    });
});

m.fn("linalg", (t) => {
    t.it("satisfies matrix identities for matmul, dot, outer, norm, lu, qr, cholesky, solve, solveTriangular, inv, det, slogdet, svd, eigh, eigvalsh, eig, eigvals, lstsq, pinv, matrixRank, cond, trace", (a) => {
        const L = M.linalg;
        const A = M.NDArray.from([[4, 2, 1], [2, 5, 3], [1, 3, 6]]);
        const b = M.NDArray.from([1, 2, 3]);
        const I3 = M.NDArray.eye(3);

        a.expect(L.dot([1, 2, 3], [4, 5, 6])).toBe(32);
        a.expect(L.outer([1, 2], [3, 4]).toArray()).toEqual([[3, 4], [6, 8]]);
        a.expect(L.trace(A)).toBe(15);
        a.expect(L.norm([3, 4])).toBeCloseTo(5, 12);
        a.expect(L.norm(A, "fro")).toBeGreaterThan(0);

        const invA = L.inv(A);
        a.expect(matMaxDiff(L.matmul(A, invA), I3)).toBeLessThan(1e-11);

        const x = L.solve(A, b);
        a.expect(L.matmul(A, x).toTypedArray()).toBeAllClose(b.toTypedArray(), 1e-11, 1e-11);

        const { L: luL, U: luU, P: luP } = L.lu(A);
        a.expect(matMaxDiff(L.matmul(luP, A), L.matmul(luL, luU))).toBeLessThan(1e-11);

        const { Q, R } = L.qr(A);
        a.expect(matMaxDiff(L.matmul(Q, R), A)).toBeLessThan(1e-11);
        a.expect(matMaxDiff(L.matmul(Q.T, Q), I3)).toBeLessThan(1e-11);
        a.expect(L.qr(A, { mode: "r" }).shape).toEqual([3, 3]);

        const chol = L.cholesky(A);
        a.expect(matMaxDiff(L.matmul(chol, chol.T), A)).toBeLessThan(1e-11);
        const triSol = L.solveTriangular(chol, b, { lower: true });
        a.expect(L.matmul(chol, triSol).toTypedArray()).toBeAllClose(b.toTypedArray(), 1e-11, 1e-11);

        const d = L.det(A);
        const sd = L.slogdet(A);
        a.expect(sd.sign * Math.exp(sd.logabsdet)).toBeCloseTo(d, 10);

        const { U, S, Vt } = L.svd(A);
        const diagS = M.NDArray.zeros([3, 3]);
        for (let i = 0; i < 3; i++) diagS.set(i, i, S.get(i));
        a.expect(matMaxDiff(L.matmul(L.matmul(U, diagS), Vt), A)).toBeLessThan(1e-11);
        a.expect(L.svd(A, { computeUv: false }).toTypedArray()).toBeAllClose(S.toTypedArray(), 1e-11, 1e-11);

        const eh = L.eigh(A);
        a.expect(L.eigvalsh(A).toTypedArray()).toBeAllClose(eh.eigenvalues.toTypedArray(), 1e-11, 1e-11);

        const eg = L.eig(A);
        const ev = L.eigvals(A);
        a.expect(eg.valuesReal.size).toBe(3);
        a.expect(ev.valuesReal.size).toBe(3);

        const ls = L.lstsq(A, b);
        a.expect(ls.rank).toBe(3);
        a.expect(ls.x.toTypedArray()).toBeAllClose(x.toTypedArray(), 1e-10, 1e-10);

        const pi = L.pinv(A);
        a.expect(matMaxDiff(L.matmul(L.matmul(A, pi), A), A)).toBeLessThan(1e-10);
        a.expect(L.matrixRank(A)).toBe(3);
        a.expect(L.cond(A)).toBeGreaterThan(1);
    });

    t.it("covers sparse solvers (sparseMatvec, sparseMatmul, cg, bicgstab, gmres) and linalg.async", async (a) => {
        const L = M.linalg;
        const csr = {
            values: new Float64Array([4, 1, 1, 3, 1, 1, 2]),
            columns: new Int32Array([0, 1, 0, 1, 2, 1, 2]),
            rowPointers: new Int32Array([0, 2, 5, 7]),
            cols: 3,
        };
        const rhs = new Float64Array([1, 2, 3]);
        const mv = L.sparseMatvec(csr, [1, 1, 1]);
        a.expect(mv.toTypedArray()).toBeAllClose([5, 5, 3], 1e-12, 1e-12);
        const mm = L.sparseMatmul(csr, [[1, 0], [0, 1], [1, 1]]);
        a.expect(mm.shape).toEqual([3, 2]);

        const cgRes = L.cg(csr, rhs, { tol: 1e-10, preconditioner: "jacobi" });
        a.expect(cgRes.converged).toBe(true);
        a.expect(L.sparseMatvec(csr, cgRes.x).toTypedArray()).toBeAllClose(rhs, 1e-8, 1e-8);

        const biRes = L.bicgstab(csr, rhs, { tol: 1e-10, preconditioner: "ilu0" });
        a.expect(biRes.converged).toBe(true);
        a.expect(biRes.x.toTypedArray()).toBeAllClose(cgRes.x.toTypedArray(), 1e-7, 1e-7);

        const gmRes = L.gmres(csr, rhs, { tol: 1e-10, restart: 10, preconditioner: "jacobi" });
        a.expect(gmRes.converged).toBe(true);
        a.expect(gmRes.x.toTypedArray()).toBeAllClose(cgRes.x.toTypedArray(), 1e-7, 1e-7);

        const A = M.NDArray.from([[4, 1], [1, 3]]);
        const b = M.NDArray.from([1, 2]);
        const [aMM, aLU, aQR, aCh, aSol, aInv, aSvd, aEh, aEg, aLs, aPi] = await Promise.all([
            L.async.matmul(A, A),
            L.async.lu(A),
            L.async.qr(A),
            L.async.cholesky(A),
            L.async.solve(A, b),
            L.async.inv(A),
            L.async.svd(A),
            L.async.eigh(A),
            L.async.eig(A),
            L.async.lstsq(A, b),
            L.async.pinv(A),
        ]);
        a.expect(aMM.shape).toEqual([2, 2]);
        a.expect(aLU.L.shape).toEqual([2, 2]);
        a.expect(aQR.Q.shape).toEqual([2, 2]);
        a.expect(aCh.shape).toEqual([2, 2]);
        a.expect(aSol.toTypedArray()).toBeAllClose(L.solve(A, b).toTypedArray(), 1e-12, 1e-12);
        a.expect(matMaxDiff(L.matmul(A, aInv), M.NDArray.eye(2))).toBeLessThan(1e-11);
        a.expect(aSvd.S.size).toBe(2);
        a.expect(aEh.eigenvalues.size).toBe(2);
        a.expect(aEg.valuesReal.size).toBe(2);
        a.expect(aLs.rank).toBe(2);
        a.expect(aPi.shape).toEqual([2, 2]);
    });
});

m.fn("numopt", (t) => {
    t.it("covers rootScalar, minimize (l-bfgs-b, nelder-mead, powell), leastSquares (trf, lm), and linprog", (a) => {
        const O = M.numopt;
        const rr = O.rootScalar((x) => x * x - 2, 1, 2, { method: "brentq", xtol: 1e-12 });
        a.expect(rr.converged).toBe(true);
        a.expect(rr.root).toBeCloseTo(Math.SQRT2, 11);

        const quad = (x) => (x[0] - 3) ** 2 + (x[1] + 2) ** 2;
        const quadGrad = (x) => [2 * (x[0] - 3), 2 * (x[1] + 2)];
        const rLbfgs = O.minimize(quad, [0, 0], { method: "l-bfgs-b", jac: quadGrad, bounds: [[0, 2], [-5, 5]] });
        a.expect(rLbfgs.success).toBe(true);
        a.expect(rLbfgs.x).toBeAllClose([2, -2], 1e-6, 1e-6);

        const rNm = O.minimize(quad, [0, 0], { method: "nelder-mead" });
        a.expect(rNm.success).toBe(true);
        a.expect(rNm.x).toBeAllClose([3, -2], 1e-4, 1e-4);

        const rPow = O.minimize(quad, [0, 0], { method: "powell" });
        a.expect(rPow.success).toBe(true);
        a.expect(rPow.x).toBeAllClose([3, -2], 1e-4, 1e-4);

        const resid = (x) => [x[0] - 1, x[1] - 2, x[0] + x[1] - 3];
        const rTrf = O.leastSquares(resid, [0, 0], { method: "trf", bounds: [[0, 10], [0, 10]], ftol: 1e-12, xtol: 1e-12 });
        a.expect(rTrf.success).toBe(true);
        a.expect(rTrf.x).toBeAllClose([1, 2], 1e-5, 1e-5);

        const rLm = O.leastSquares(resid, [0, 0], { method: "lm" });
        a.expect(rLm.success).toBe(true);
        a.expect(rLm.x).toBeAllClose([1, 2], 1e-6, 1e-6);

        const lp = O.linprog([-1, -2], {
            A_ub: [[1, 1], [1, 0], [0, 1]],
            b_ub: [4, 3, 3],
            bounds: [[0, null], [0, null]],
            method: "highs",
        });
        a.expect(lp.success).toBe(true);
        a.expect(lp.status).toBe(0);
        a.expect(lp.x).toBeAllClose([1, 3], 1e-8, 1e-8);
        a.expect(lp.fun).toBeCloseTo(-7, 8);
    });
});

m.fn("integrate", (t) => {
    t.it("solves ODEs with rk45 and radau, denseOutput, tEval, and terminal events", (a) => {
        const decay = (_t, y) => [-0.5 * y[0]];
        const rRk = M.integrate.solveIVP(decay, [0, 2], [1], {
            method: "rk45",
            tEval: [0, 1, 2],
            denseOutput: true,
            rtol: 1e-8,
            atol: 1e-10,
        });
        a.expect(rRk.success).toBe(true);
        a.expect(rRk.y.get(0, 2)).toBeCloseTo(Math.exp(-1), 6);
        a.expect(rRk.sol(1)[0]).toBeCloseTo(Math.exp(-0.5), 6);

        const rRadau = M.integrate.solveIVP(decay, [0, 2], [1], {
            method: "radau",
            jac: () => [[-0.5]],
            rtol: 1e-7,
            atol: 1e-9,
        });
        a.expect(rRadau.success).toBe(true);
        a.expect(rRadau.y.get(0, rRadau.t.length - 1)).toBeCloseTo(Math.exp(-1), 5);

        const hitHalf = (_t, y) => y[0] - 0.5;
        hitHalf.terminal = true;
        hitHalf.direction = -1;
        const rEv = M.integrate.solveIVP(decay, [0, 5], [1], { events: hitHalf, rtol: 1e-8, atol: 1e-10 });
        a.expect(rEv.tEvents[0][0]).toBeCloseTo(2 * Math.LN2, 5);
    });
});

m.cls("Expression", (c) => {
    c.fn("eval", (t) => {
        t.it("compiles arithmetic expressions, lists free variables, and evaluates own data properties", (a) => {
            const expr = new M.Expression("2 * x + y ^ 2 - 1");
            a.expect(expr.variables()).toEqual(["x", "y"]);
            a.expect(expr.eval({ x: 3, y: 4 })).toBe(21);
            a.expect(() => new M.Expression("2 + * 3")).toThrow();
            verify.hostileArgs(a, (x) => new M.Expression(x));
        });
    });
});

m.fn("prototypeIntegrity", (t) => {
    t.it("preserves built-in prototypes across mathx operations", (a) => {
        verify.prototypeIntegrity(a, () => {
            M.erf(0.5);
            M.stats.mean([1, 2, 3]);
            M.signal.fft([1, 2, 3, 4]);
            M.linalg.inv([[2, 0], [0, 2]]);
            new M.Expression("x + 1").eval({ x: 2 });
        });
    });
});

m.run();

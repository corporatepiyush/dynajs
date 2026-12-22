// covers: contract dyna:ts.* -- function-level spec for rolling, ewm, acf, pacf, stlDecompose, adfuller, dtw, Kalman
import { describeModule, gen, TestRng, verify } from "dyna:test";
import * as TS from "dyna:ts";

const m = describeModule("dyna:ts");

function close(a, b, rtol = 1e-8, atol = 1e-8) {
    if (Number.isNaN(a) && Number.isNaN(b)) return true;
    if (a === b) return true;
    return Math.abs(a - b) <= atol + rtol * Math.max(Math.abs(a), Math.abs(b));
}

function allCloseArr(got, want, rtol = 1e-8, atol = 1e-8) {
    if (got.length !== want.length) return false;
    for (let i = 0; i < got.length; i++) {
        if (!close(got[i], want[i], rtol, atol)) return false;
    }
    return true;
}

function refRollingMean(arr, w, minPeriods) {
    const out = new Float64Array(arr.length);
    for (let i = 0; i < arr.length; i++) {
        const start = Math.max(0, i - w + 1);
        let sum = 0;
        let cnt = 0;
        for (let j = start; j <= i; j++) {
            if (Number.isFinite(arr[j])) {
                sum += arr[j];
                cnt++;
            }
        }
        out[i] = cnt >= minPeriods ? sum / cnt : NaN;
    }
    return out;
}

function refRollingVar(arr, w, minPeriods, ddof) {
    const out = new Float64Array(arr.length);
    for (let i = 0; i < arr.length; i++) {
        const start = Math.max(0, i - w + 1);
        const vals = [];
        for (let j = start; j <= i; j++) {
            if (Number.isFinite(arr[j])) vals.push(arr[j]);
        }
        if (vals.length < minPeriods || vals.length <= ddof) {
            out[i] = NaN;
            continue;
        }
        let mu = 0;
        for (const v of vals) mu += v;
        mu /= vals.length;
        let s2 = 0;
        for (const v of vals) s2 += (v - mu) * (v - mu);
        out[i] = s2 / (vals.length - ddof);
    }
    return out;
}

function refRollingQuantile(arr, w, q, minPeriods) {
    const out = new Float64Array(arr.length);
    for (let i = 0; i < arr.length; i++) {
        const start = Math.max(0, i - w + 1);
        const vals = [];
        for (let j = start; j <= i; j++) {
            if (Number.isFinite(arr[j])) vals.push(arr[j]);
        }
        if (vals.length < minPeriods) {
            out[i] = NaN;
            continue;
        }
        vals.sort((x, y) => x - y);
        const pos = q * (vals.length - 1);
        const lo = Math.floor(pos);
        const hi = Math.ceil(pos);
        const frac = pos - lo;
        out[i] = vals[lo] * (1 - frac) + vals[hi] * frac;
    }
    return out;
}

const seriesGen = gen.tuple(
    gen.array(gen.float(-50, 50), { min: 5, max: 40 }),
    gen.int(2, 7),
);

m.fn("rollingMean", (t) => {
    t.it("matches scalar reference differentially and handles { values, index }, NaNs, and batch inputs", (a) => {
        verify.differential(a, {
            gen: seriesGen,
            trials: 60,
            seed: 401,
            impl: ([arr, w]) => TS.rollingMean(arr, w, { minPeriods: 2 }),
            oracle: ([arr, w]) => refRollingMean(arr, w, 2),
            compare: (got, want) => allCloseArr(got, want, 1e-9, 1e-9),
        });

        const wrapped = TS.rollingMean({ values: new Float64Array([1, 2, NaN, 4, 5]), index: [0, 1, 2, 3, 4] }, 3, { minPeriods: 2 });
        const refWrapped = refRollingMean([1, 2, NaN, 4, 5], 3, 2);
        a.expect(wrapped[0]).toBeNaN();
        a.expect(wrapped.subarray(1)).toBeAllClose(refWrapped.subarray(1), 1e-9, 1e-9);

        const batch = TS.rollingMean([[1, 10], [2, 20], [3, 30], [4, 40]], 2);
        a.expect(Array.isArray(batch)).toBe(true);
        a.expect(batch).toHaveLength(4);
        a.expect(batch[0][0]).toBeNaN();
        a.expect(batch[0][1]).toBeNaN();
        a.expect(batch[1]).toBeAllClose([1.5, 15], 1e-9, 1e-9);
        a.expect(batch[2]).toBeAllClose([2.5, 25], 1e-9, 1e-9);
        a.expect(batch[3]).toBeAllClose([3.5, 35], 1e-9, 1e-9);

        a.expect(() => TS.rollingMean([1, 2, 3], 0)).toThrow(RangeError);
        a.expect(() => TS.rollingMean([1, 2, 3], 2, { bogus: 1 })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => TS.rollingMean(x, 2));
    });
});

m.fn("rollingVar", (t) => {
    t.it("matches two-pass reference for ddof=1 and ddof=0 and supports batch input", (a) => {
        verify.differential(a, {
            gen: seriesGen,
            trials: 60,
            seed: 402,
            impl: ([arr, w]) => TS.rollingVar(arr, w, { minPeriods: 2, ddof: 1 }),
            oracle: ([arr, w]) => refRollingVar(arr, w, 2, 1),
            compare: (got, want) => allCloseArr(got, want, 1e-7, 1e-7),
        });

        const pop = TS.rollingVar([1, 2, 3, 4, 5], 3, { ddof: 0 });
        const refPop = refRollingVar([1, 2, 3, 4, 5], 3, 3, 0);
        a.expect(pop[0]).toBeNaN();
        a.expect(pop[1]).toBeNaN();
        a.expect(pop.subarray(2)).toBeAllClose(refPop.subarray(2), 1e-9, 1e-9);

        const batch = TS.rollingVar([[1, 10], [3, 20], [5, 30]], 2, { ddof: 0 });
        a.expect(batch).toHaveLength(3);
        a.expect(batch[0][0]).toBeNaN();
        a.expect(batch[0][1]).toBeNaN();
        a.expect(batch[1]).toBeAllClose([1, 25], 1e-9, 1e-9);
        a.expect(batch[2]).toBeAllClose([1, 25], 1e-9, 1e-9);
    });
});

m.fn("rollingStd", (t) => {
    t.it("equals sqrt of rollingVar for single and batch inputs", (a) => {
        const s = new Float64Array([2, 4, 4, 4, 5, 5, 7, 9]);
        const v = TS.rollingVar(s, 4, { ddof: 1 });
        const st = TS.rollingStd(s, 4, { ddof: 1 });
        a.expect(st[0]).toBeNaN();
        a.expect(st[1]).toBeNaN();
        a.expect(st[2]).toBeNaN();
        a.expect(st.subarray(3)).toBeAllClose(Float64Array.from(v.subarray(3), (x) => Math.sqrt(x)), 1e-9, 1e-9);

        const batch = TS.rollingStd([[1, 0], [3, 4], [5, 8]], 2, { ddof: 0 });
        a.expect(batch).toHaveLength(3);
        a.expect(batch[0][0]).toBeNaN();
        a.expect(batch[0][1]).toBeNaN();
        a.expect(batch[1]).toBeAllClose([1, 2], 1e-9, 1e-9);
        a.expect(batch[2]).toBeAllClose([1, 2], 1e-9, 1e-9);
    });
});

m.fn("rollingQuantile", (t) => {
    t.it("matches sorted linear-interpolation oracle differentially", async (a) => {
        const rng = new TestRng(403);
        for (let tr = 0; tr < 40; tr++) {
            const len = rng.int(5, 40);
            const w = rng.int(2, 7);
            const arr = Array.from({ length: len }, () => rng.float(-50, 50));
            const got = await TS.rollingQuantile(arr, w, 0.25, { minPeriods: 2 });
            const want = refRollingQuantile(arr, w, 0.25, 2);
            a.ok(allCloseArr(got, want, 1e-9, 1e-9), `trial ${tr} mismatch`);
        }
        await a.rejects(TS.rollingQuantile([1, 2, 3], 2, 1.5), RangeError);
        await a.rejects(TS.rollingQuantile([1, 2, 3], 2, -0.1), RangeError);
    });
});

m.fn("ewm", (t) => {
    t.it("supports span, alpha, halflife, com, adjust, ignoreNA, minPeriods and mean/var/std", (a) => {
        const data = [1, 2, 3, 4, 5, 6];
        const bySpan = TS.ewm(data, { span: 3 }).mean();
        const byAlpha = TS.ewm(data, { alpha: 0.5 }).mean();
        const byCom = TS.ewm(data, { com: 1 }).mean();
        a.expect(bySpan).toBeAllClose(byAlpha, 1e-12, 1e-12);
        a.expect(bySpan).toBeAllClose(byCom, 1e-12, 1e-12);

        const hl = TS.ewm(data, { halflife: 1 }).mean();
        a.expect(hl).toBeAllClose(byAlpha, 1e-12, 1e-12);

        const unadj = TS.ewm([10, 20, 30], { alpha: 0.5, adjust: false }).mean();
        a.expect(unadj).toBeAllClose([10, 15, 22.5], 1e-12, 1e-12);

        const withNa = TS.ewm([1, NaN, 3, 5], { alpha: 0.5, ignoreNA: true, minPeriods: 2 }).mean();
        a.expect(withNa[0]).toBeNaN();
        a.expect(withNa[1]).toBeNaN();
        a.expect(Number.isFinite(withNa[2])).toBe(true);

        const w = TS.ewm(data, { alpha: 0.4 });
        const v1 = w.var({ ddof: 1 });
        const s1 = w.std({ ddof: 1 });
        const v0 = w.var(0);
        const s0 = w.std(0);
        a.expect(v1[0]).toBeNaN();
        a.expect(s1[0]).toBeNaN();
        a.expect(s1.subarray(1)).toBeAllClose(Float64Array.from(v1.subarray(1), (x) => Math.sqrt(x)), 1e-12, 1e-12);
        a.expect(s0).toBeAllClose(Float64Array.from(v0, (x) => Math.sqrt(x)), 1e-12, 1e-12);

        a.expect(() => TS.ewm(data, { span: 3, alpha: 0.5 })).toThrow(RangeError);
        a.expect(() => TS.ewm(data, {})).toThrow(RangeError);
        a.expect(() => TS.ewm(data, { alpha: 0.5, bogus: 1 })).toThrow(TypeError);
    });
});

m.fn("acf", (t) => {
    t.it("computes autocorrelation with lag-0 == 1, adjusted mode, and Bartlett confidence bounds", async (a) => {
        const rng = new TestRng(42);
        const ar1 = new Float64Array(400);
        ar1[0] = 0;
        for (let i = 1; i < ar1.length; i++) {
            ar1[i] = 0.8 * ar1[i - 1] + rng.float(-1, 1);
        }
        const r = await TS.acf(ar1, { nlags: 5, adjusted: false });
        a.expect(r).toBeInstanceOf(Float64Array);
        a.expect(r).toHaveLength(6);
        a.expect(r[0]).toBeCloseTo(1, 12);
        a.expect(r[1]).toBeBetween(0.6, 0.95);
        a.expect(r[1]).toBeGreaterThan(r[3]);

        const rAdj = await TS.acf(ar1, { nlags: 5, adjusted: true });
        a.expect(rAdj[0]).toBeCloseTo(1, 12);

        const conf = await TS.acf(ar1, { nlags: 5, alpha: 0.05 });
        a.expect(conf.values).toHaveLength(6);
        a.expect(conf.lower).toHaveLength(6);
        a.expect(conf.upper).toHaveLength(6);
        for (let k = 1; k <= 5; k++) {
            a.expect(conf.lower[k]).toBeLessThanOrEqual(conf.values[k]);
            a.expect(conf.upper[k]).toBeGreaterThanOrEqual(conf.values[k]);
        }
    });
});

m.fn("pacf", (t) => {
    t.it("recovers AR(1) cutoff structure via Levinson-Durbin", async (a) => {
        const rng = new TestRng(77);
        const ar1 = new Float64Array(500);
        for (let i = 1; i < ar1.length; i++) {
            ar1[i] = 0.75 * ar1[i - 1] + rng.float(-1, 1);
        }
        const p = await TS.pacf(ar1, { nlags: 5 });
        a.expect(p).toBeInstanceOf(Float64Array);
        a.expect(p).toHaveLength(6);
        a.expect(p[0]).toBeCloseTo(1, 12);
        a.expect(p[1]).toBeBetween(0.55, 0.9);
        a.expect(Math.abs(p[2])).toBeLessThan(0.2);
    });
});

m.fn("stlDecompose", (t) => {
    t.it("satisfies trend + seasonal + resid == series and supports robust and degree/jump options", async (a) => {
        const period = 12;
        const n = 72;
        const y = new Float64Array(n);
        for (let i = 0; i < n; i++) {
            y[i] = 10 + 0.25 * i + 4 * Math.sin((2 * Math.PI * i) / period);
        }
        const res = await TS.stlDecompose(y, period, {
            seasonal: 7,
            trend: 19,
            lowPass: 13,
            seasonalDeg: 1,
            trendDeg: 1,
            lowPassDeg: 1,
            seasonalJump: 1,
            trendJump: 1,
            lowPassJump: 1,
            robust: false,
            innerIter: 2,
            outerIter: 0,
        });
        a.expect(res.trend).toHaveLength(n);
        a.expect(res.seasonal).toHaveLength(n);
        a.expect(res.resid).toHaveLength(n);
        a.expect(res.weights).toHaveLength(n);

        const recon = new Float64Array(n);
        for (let i = 0; i < n; i++) {
            recon[i] = res.trend[i] + res.seasonal[i] + res.resid[i];
        }
        a.expect(recon).toBeAllClose(y, 1e-10, 1e-10);

        const yOutlier = new Float64Array(y);
        yOutlier[30] += 50;
        const robustRes = await TS.stlDecompose(yOutlier, period, { robust: true, innerIter: 1, outerIter: 5 });
        a.expect(robustRes.weights[30]).toBeLessThan(0.5);
    });
});

m.fn("adfuller", (t) => {
    t.it("distinguishes stationary series from random walk and supports regression and autolag modes", async (a) => {
        const rng = new TestRng(1234);
        const n = 200;
        const stationary = new Float64Array(n);
        const rw = new Float64Array(n);
        for (let i = 0; i < n; i++) {
            const e = rng.float(-1, 1);
            stationary[i] = e;
            rw[i] = (i > 0 ? rw[i - 1] : 0) + e;
        }
        const resStat = await TS.adfuller(stationary, { regression: "c", autolag: "AIC" });
        a.expect(resStat.pvalue).toBeLessThan(0.05);
        a.expect(resStat.statistic).toBeLessThan(resStat.criticalValues["5%"]);
        a.expect(resStat.nobs).toBeGreaterThan(100);
        a.expect(typeof resStat.usedlag).toBe("number");
        a.expect(typeof resStat.icbest).toBe("number");

        const resRw = await TS.adfuller(rw, { regression: "c", autolag: "BIC" });
        a.expect(resRw.pvalue).toBeGreaterThan(0.05);

        const resCt = await TS.adfuller(stationary, { maxlag: 2, regression: "ct", autolag: null });
        a.expect(resCt.usedlag).toBe(2);

        const resCtt = await TS.adfuller(stationary, { regression: "ctt", autolag: "t-stat" });
        a.expect(resCtt.criticalValues).toHaveKeys(["1%", "5%", "10%"]);

        const resN = await TS.adfuller(stationary, { regression: "n", maxlag: 1, autolag: null });
        a.expect(Number.isFinite(resN.statistic)).toBe(true);
    });
});

m.fn("dtw", (t) => {
    t.it("computes exact distance, supports metrics, Sakoe-Chiba band, path recovery, and multivariate series", async (a) => {
        const s1 = [0, 1, 2, 3, 2, 1, 0];
        const s2 = [0, 0, 1, 2, 3, 3, 2, 1, 0];
        const same = await TS.dtw(s1, s2, { dist: "abs", returnPath: true });
        a.expect(same.distance).toBeCloseTo(0, 12);
        a.expect(Array.isArray(same.path)).toBe(true);
        a.expect(same.path[0]).toEqual([0, 0]);
        a.expect(same.path[same.path.length - 1]).toEqual([s1.length - 1, s2.length - 1]);

        const euc = await TS.dtw([1, 2, 3], [2, 3, 4], { dist: "euclidean", band: 2 });
        const sq = await TS.dtw([1, 2, 3], [2, 3, 4], { dist: "sqeuclidean", band: 2 });
        a.expect(euc.distance).toBeGreaterThan(0);
        a.expect(sq.distance).toBeGreaterThan(0);

        const mvA = [[1, 0], [0, 1], [1, 1]];
        const mvB = [[1, 0], [0, 1], [1, 1]];
        const cos = await TS.dtw(mvA, mvB, { dist: "cosine" });
        a.expect(cos.distance).toBeCloseTo(0, 12);
    });
});

m.cls("KalmanFilter", (c) => {
    c.fn("constructor", (t) => {
        t.it("initializes state x, covariance P, and logLikelihood", (a) => {
            const kf = new TS.KalmanFilter({
                dimX: 2,
                dimZ: 1,
                F: [[1, 1], [0, 1]],
                H: [[1, 0]],
                Q: [[0.01, 0], [0, 0.01]],
                R: [[0.5]],
                x0: [0, 1],
                P0: [[1, 0], [0, 1]],
            });
            a.expect(kf.x).toBeAllClose([0, 1], 1e-12, 1e-12);
            a.expect(kf.P).toHaveLength(2);
            a.expect(kf.P[0]).toBeAllClose([1, 0], 1e-12, 1e-12);
            a.expect(kf.logLikelihood).toBe(0);
        });
    });

    c.fn("predict", (t) => {
        t.it("supports linear prediction, control input B/u, and EKF fx/FJac", (a) => {
            const kf = new TS.KalmanFilter({
                dimX: 2,
                dimZ: 1,
                F: [[1, 1], [0, 1]],
                H: [[1, 0]],
                Q: [[0, 0], [0, 0]],
                R: [[1]],
                x0: [1, 2],
                P0: [[1, 0], [0, 1]],
            });
            const ret = kf.predict({ B: [[0.5], [1]], u: [2] });
            a.expect(ret).toBe(kf);
            a.expect(kf.x).toBeAllClose([4, 4], 1e-12, 1e-12);

            kf.predict({
                fx: (x) => [x[0] + x[1], x[1]],
                FJac: () => [[1, 1], [0, 1]],
            });
            a.expect(kf.x).toBeAllClose([8, 4], 1e-12, 1e-12);
        });
    });

    c.fn("update", (t) => {
        t.it("updates state with Joseph-form covariance, skips null/undefined, and supports EKF hx/HJac", (a) => {
            const kf = new TS.KalmanFilter({
                dimX: 1,
                dimZ: 1,
                F: [[1]],
                H: [[1]],
                Q: [[0.1]],
                R: [[1]],
                x0: [0],
                P0: [[1]],
            });
            const pBefore = kf.P[0][0];
            kf.update([2]);
            a.expect(kf.x[0]).toBeCloseTo(1, 12);
            a.expect(kf.P[0][0]).toBeLessThan(pBefore);
            a.expect(kf.logLikelihood).toBeLessThan(0);

            const xBeforeNull = kf.x[0];
            kf.update(null);
            kf.update(undefined);
            a.expect(kf.x[0]).toBe(xBeforeNull);

            kf.update([4], {
                hx: (x) => [x[0] * x[0]],
                HJac: (x) => [[2 * x[0]]],
            });
            a.expect(kf.x[0]).toBeGreaterThan(xBeforeNull);
        });
    });

    c.fn("filter", (t) => {
        t.it("tracks a linear trajectory over batch observations with missing steps", (a) => {
            const kf = new TS.KalmanFilter({
                dimX: 2,
                dimZ: 1,
                F: [[1, 1], [0, 1]],
                H: [[1, 0]],
                Q: [[0.01, 0], [0, 0.01]],
                R: [[0.1]],
                x0: [0, 1],
                P0: [[1, 0], [0, 1]],
            });
            const obs = [[1], [2], null, [4], [5], [6], [7], [8]];
            const res = kf.filter(obs);
            a.expect(res.x).toHaveLength(obs.length);
            a.expect(res.P).toHaveLength(obs.length);
            a.expect(res.x[obs.length - 1][0]).toBeCloseTo(8, 1);
            a.expect(res.x[obs.length - 1][1]).toBeCloseTo(1, 1);
            a.expect(Number.isFinite(res.logLikelihood)).toBe(true);
        });
    });

    c.fn("smooth", (t) => {
        t.it("reduces posterior variance compared to forward filter via RTS smoother", (a) => {
            const opts = {
                dimX: 2,
                dimZ: 1,
                F: [[1, 1], [0, 1]],
                H: [[1, 0]],
                Q: [[0.05, 0], [0, 0.05]],
                R: [[1.0]],
                x0: [0, 0],
                P0: [[5, 0], [0, 5]],
            };
            const obs = [[1], [2.1], [2.9], [4.2], [4.8], [6.1], [7.0], [8.1]];
            const filt = new TS.KalmanFilter(opts).filter(obs);
            const sm = new TS.KalmanFilter(opts).smooth(obs);
            a.expect(sm.x).toHaveLength(obs.length);
            a.expect(sm.P[2][0][0]).toBeLessThanOrEqual(filt.P[2][0][0] + 1e-12);
            a.expect(sm.P[obs.length - 1][0][0]).toBeCloseTo(filt.P[obs.length - 1][0][0], 10);
        });
    });
});

m.fn("prototypeIntegrity", (t) => {
    t.it("preserves built-in prototypes across dyna:ts calls", async (a) => {
        verify.prototypeIntegrity(a, () => {
            TS.rollingMean([1, 2, 3, 4, 5], 3);
            TS.ewm([1, 2, 3, 4], { span: 2 }).mean();
        });
        await TS.dtw([1, 2, 3], [1, 2, 3]);
    });
});

m.run();

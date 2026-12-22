// covers: contract dyna:ts.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as TS from "dyna:ts";

const t = suite("ts-parametric");
const tr = createTracker("ts");

function refRollingMean(arr, w, minP) {
    const out = new Float64Array(arr.length);
    for (let i = 0; i < arr.length; i++) {
        let s = 0, c = 0;
        for (let j = Math.max(0, i - w + 1); j <= i; j++) {
            if (Number.isFinite(arr[j])) { s += arr[j]; c++; }
        }
        out[i] = c >= minP ? s / c : NaN;
    }
    return out;
}

t.test("rollingMean, rollingStd, rollingVar, rollingQuantile, ewm parity and batch inputs", async (a) => {
    const rng = makeRng(4901);
    const iters = sanScale(80, 30);

    for (let i = 0; i < iters; i++) {
        const n = rng.range(5, 40);
        const w = rng.range(2, Math.min(8, n));
        const xs = new Float64Array(n);
        for (let k = 0; k < n; k++) xs[k] = (rng.float() - 0.5) * 100;

        const rm = TS.rollingMean(xs, w);
        const ref = refRollingMean(xs, w, w);
        const rv = TS.rollingVar(xs, w, { ddof: 1 });
        const rs = TS.rollingStd(xs, w, { ddof: 1 });
        for (let k = 0; k < n; k++) {
            if (Number.isNaN(ref[k])) a.ok(Number.isNaN(rm[k]));
            else {
                a.near(rm[k], ref[k], 1e-10);
                a.ok(rv[k] >= -1e-12);
                a.near(rs[k], Math.sqrt(Math.max(0, rv[k])), 1e-10);
            }
        }
        tr.hitN("random", 3, "rolling.meanStdVar");
    }

    const s1 = new Float64Array([1, 2, 3, 4, 5, 6, 7, 8]);
    const s2 = new Float64Array([10, 20, 30, 40, 50, 60, 70, 80]);
    const batchRows = Array.from({ length: 8 }, (_, k) => new Float64Array([s1[k], s2[k]]));
    const batchMean = TS.rollingMean(batchRows, 3);
    a.eq(batchMean.length, 8);
    a.near(batchMean[2][0], 2, 1e-12);
    a.near(batchMean[2][1], 20, 1e-12);
    const batchStd = TS.rollingStd(batchRows, 3);
    const batchVar = TS.rollingVar(batchRows, 3);
    a.eq(batchStd.length, 8);
    a.eq(batchVar.length, 8);
    const objIn = TS.rollingMean({ values: s1, index: [0, 1, 2, 3, 4, 5, 6, 7] }, 3);
    a.near(objIn[2], 2, 1e-12);

    const rq = await TS.rollingQuantile(s1, 3, 0.5);
    a.eq(rq.length, 8);
    a.near(rq[2], 2, 1e-12);
    a.near(rq[7], 7, 1e-12);

    for (const opt of [{ span: 3 }, { alpha: 0.5 }, { halflife: 2 }, { com: 1 }]) {
        const ew = TS.ewm(s1, { ...opt, adjust: true });
        const em = ew.mean(), es = ew.std({ ddof: 1 }), ev = ew.var({ ddof: 1 });
        a.eq(em.length, 8);
        a.eq(es.length, 8);
        a.eq(ev.length, 8);
        a.near(em[0], 1, 1e-12);
        tr.hitN("edge", 3, "ewm");
    }
    tr.hitN("edge", 8, "rolling.batchAndQuantile");
});

t.test("acf, pacf, stlDecompose, adfuller, dtw, and KalmanFilter (linear, missing, EKF, smooth)", async (a) => {
    const rng = makeRng(4902);
    const n = 96;
    const seasonalSeries = new Float64Array(n);
    for (let i = 0; i < n; i++) {
        seasonalSeries[i] = 10 + 0.2 * i + 5 * Math.sin((2 * Math.PI * i) / 12) + (rng.float() - 0.5) * 0.2;
    }

    const acfVals = await TS.acf(seasonalSeries, { nlags: 12 });
    a.eq(acfVals.length, 13);
    a.near(acfVals[0], 1.0, 1e-12);

    const acfConf = await TS.acf(seasonalSeries, { nlags: 12, alpha: 0.05 });
    a.eq(acfConf.values.length, 13);
    a.eq(acfConf.lower.length, 13);
    a.eq(acfConf.upper.length, 13);

    const pacfVals = await TS.pacf(seasonalSeries, { nlags: 10 });
    a.eq(pacfVals.length, 11);
    a.near(pacfVals[0], 1.0, 1e-12);

    const stl = await TS.stlDecompose(seasonalSeries, 12, { robust: true });
    a.eq(stl.trend.length, n);
    a.eq(stl.seasonal.length, n);
    a.eq(stl.resid.length, n);
    a.eq(stl.weights.length, n);
    for (let i = 0; i < n; i++) {
        a.near(stl.trend[i] + stl.seasonal[i] + stl.resid[i], seasonalSeries[i], 1e-9, "STL exact additive identity");
    }

    const stationary = new Float64Array(120);
    for (let i = 0; i < 120; i++) stationary[i] = (rng.float() - 0.5) * 2;
    const adf = await TS.adfuller(stationary, { regression: "c", autolag: "AIC" });
    a.ok(Number.isFinite(adf.statistic));
    a.ok(adf.pvalue >= 0 && adf.pvalue <= 1);
    a.ok(adf.criticalValues["1%"] < adf.criticalValues["5%"] && adf.criticalValues["5%"] < adf.criticalValues["10%"]);

    for (const dist of ["euclidean", "sqeuclidean", "abs"]) {
        const dSame = await TS.dtw([1, 2, 3, 4], [1, 2, 3, 4], { dist, returnPath: true });
        a.near(dSame.distance, 0, 1e-12);
        a.ok(Array.isArray(dSame.path) && dSame.path.length >= 4);
        const dShift = await TS.dtw([1, 2, 3, 4], [1, 1, 2, 3, 4], { dist, band: 3 });
        a.ok(Number.isFinite(dShift.distance) && dShift.distance >= 0);
        tr.hitN("invariant", 2, `dtw.${dist}`);
    }
    tr.hitN("invariant", 16, "ts.spectralAndDecomp");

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
    const obs = [];
    for (let i = 0; i < 30; i++) obs.push(i === 10 ? null : [i + (rng.float() - 0.5) * 0.2]);
    const filt = kf.filter(obs);
    const smth = kf.smooth(obs);
    a.eq(filt.x.length, 30);
    a.eq(smth.x.length, 30);
    a.ok(Number.isFinite(filt.logLikelihood));
    a.near(smth.x[29][0], 29, 1.0);

    const kfStep = new TS.KalmanFilter({ dimX: 1, dimZ: 1, F: [[1]], H: [[1]], Q: [[0.1]], R: [[0.1]], x0: [0], P0: [[1]] });
    a.eq(kfStep.predict(), kfStep);
    a.eq(kfStep.update([5]), kfStep);
    a.ok(kfStep.x[0] > 0 && kfStep.x[0] < 5);
    a.eq(kfStep.P.length, 1);
    a.ok(Number.isFinite(kfStep.logLikelihood));

    for (let i = 0; i < sanScale(220, 80); i++) {
        kfStep.predict().update(i % 5 === 0 ? null : [10 + (rng.float() - 0.5)]);
        a.ok(Number.isFinite(kfStep.x[0]));
        tr.hit("random", "KalmanFilter.step");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

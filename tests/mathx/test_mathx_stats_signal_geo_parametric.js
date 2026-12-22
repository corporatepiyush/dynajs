// covers: contract dyna:mathx.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as MX from "dyna:mathx";

const t = suite("mathx-stats-signal-geo-parametric");
const tr = createTracker("mathx-ssg");

t.test("mathx.stats reductions, distributions, hypothesis tests, rankData, pAdjust, psi, bootstrap", async (a) => {
    const S = MX.stats;
    const xs = new Float64Array([1, 2, 3, 4, 5, 6, 7, 8, 9, 10]);
    const ys = new Float64Array([2, 4, 5, 8, 10, 12, 13, 16, 18, 20]);

    a.eq(S.sum(xs), 55);
    a.eq(S.mean(xs), 5.5);
    a.near(S.variance(xs), 9.166666666666666, 1e-12);
    a.near(S.stddev(xs), Math.sqrt(S.variance(xs)), 1e-12);
    a.eq(S.median(xs), 5.5);
    a.eq(S.quantile(xs, 0.5), 5.5);
    a.eq(S.min(xs), 1);
    a.eq(S.max(xs), 10);
    a.ok(S.cov(xs, ys) > 0 && S.corr(xs, ys) > 0.99);

    a.near(S.normCdf(0), 0.5, 1e-12);
    a.near(S.normSf(1.5) + S.normCdf(1.5), 1, 1e-12);
    a.near(S.normPpf(S.normCdf(1.23)), 1.23, 1e-12);
    a.near(S.normPdf(0), 1 / Math.sqrt(2 * Math.PI), 1e-12);
    a.eq(S.normCdf([0, 1]).length, 2);

    a.near(S.tPpf(S.tCdf(1.5, 10), 10), 1.5, 1e-9);
    a.near(S.tSf(1.5, 10) + S.tCdf(1.5, 10), 1, 1e-12);
    a.ok(S.tPdf(0, 10) > 0);
    a.near(S.chi2Ppf(S.chi2Cdf(5, 4), 4), 5, 1e-9);
    a.near(S.chi2Sf(5, 4) + S.chi2Cdf(5, 4), 1, 1e-12);
    a.ok(S.chi2Pdf(3, 4) > 0);
    a.near(S.fPpf(S.fCdf(2.5, 5, 10), 5, 10), 2.5, 1e-9);
    a.near(S.fSf(2.5, 5, 10) + S.fCdf(2.5, 5, 10), 1, 1e-12);
    a.near(S.binomPmf(2, 4, 0.5), 0.375, 1e-12);
    a.near(S.binomCdf(2, 4, 0.5) + S.binomSf(2, 4, 0.5), 1, 1e-12);
    a.near(S.poissonPmf(0, 2), Math.exp(-2), 1e-12);
    a.near(S.poissonCdf(2, 2) + S.poissonSf(2, 2), 1, 1e-12);
    a.ok(S.kolmogorovSf(1.36) > 0.04 && S.kolmogorovSf(1.36) < 0.06);

    a.eq(S.ttest1samp(xs, 5.5).statistic, 0);
    a.ok(S.ttestInd(xs, ys, { equalVar: false }).pvalue < 0.05);
    a.ok(S.ttestRel(xs, ys).pvalue < 0.01);
    a.ok(S.proportionsZTest(30, 100, 50, 100).pvalue < 0.05);
    a.ok(S.mannWhitneyU(xs, ys).pvalue >= 0);
    a.ok(S.ks2Samp(xs, ys).statistic > 0);
    a.ok(S.pearson(xs, ys).statistic > 0.99);
    a.near(S.spearman(xs, ys).statistic, 1, 1e-12);
    a.eq(S.chiSquare([10, 10, 10]).statistic, 0);
    a.eq(S.chi2Contingency([[10, 20], [20, 10]]).df, 1);
    a.deep(Array.from(S.rankData([30, 10, 20, 10])), [4, 1.5, 3, 1.5]);
    a.eq(S.pAdjust([0.01, 0.04, 0.2], "bh").length, 3);
    a.ok(S.psi(xs, ys, { bins: 4 }) >= 0);
    a.eq(S.psiCounts([10, 20], [10, 20]), 0);
    const boot = await S.bootstrap(xs, { resamples: 200, seed: 42 });
    a.ok(boot.low <= boot.estimate && boot.estimate <= boot.high);
    tr.hitN("edge", 44, "mathx.stats");
});

t.test("mathx.signal FFT, filters, windows, convolution, welch, hilbert, goertzel, bls", (a) => {
    const G = MX.signal;
    const rng = makeRng(5901);

    for (const n of [8, 15, 16, 32, 60]) {
        const re = new Float64Array(n), im = new Float64Array(n);
        for (let i = 0; i < n; i++) { re[i] = rng.float() - 0.5; im[i] = rng.float() - 0.5; }
        const F = G.fft(re, im);
        const B = G.ifft(F.re, F.im);
        for (let i = 0; i < n; i++) {
            a.near(B.re[i], re[i], 1e-10);
            a.near(B.im[i], im[i], 1e-10);
        }
        const R = G.rfft(re);
        const IR = G.irfft(R.re, R.im, n);
        for (let i = 0; i < n; i++) a.near(IR[i], re[i], 1e-10);
        a.eq(G.fftfreq(n, 1).length, n);
        a.eq(G.rfftfreq(n, 1).length, Math.floor(n / 2) + 1);
        tr.hitN("roundtrip", 4, "signal.fft");
    }

    for (const win of ["boxcar", "hann", "hamming", "blackman", "bartlett", "kaiser"]) {
        const w = G.getWindow(win, 16, win === "kaiser" ? { beta: 5 } : undefined);
        a.eq(w.length, 16);
        tr.hit("edge", `window.${win}`);
    }
    a.ok(G.kaiserBeta(60) > 5);
    a.ok(G.kaiserOrd(60, 0.1).numtaps > 10);
    const fir = G.firwin(15, 0.3, { window: "hamming" });
    a.eq(fir.length, 15);
    const sig = new Float64Array(64);
    for (let i = 0; i < 64; i++) sig[i] = Math.sin(0.2 * i);
    a.eq(G.lfilter(fir, [1], sig).length, 64);

    const bq = G.biquad("lowpass", 0.25, { q: 0.707, fs: 2 });
    a.eq(bq.length, 6);
    const but = G.butter(4, 0.25, { btype: "lowpass" });
    a.eq(G.sosfilt(but, sig).length, 64);
    a.eq(G.freqz(fir, [1], { n: 32 }).w.length, 32);
    a.eq(G.sosfreqz(but, { n: 32 }).w.length, 32);
    a.eq(G.convolve([1, 2, 3], [4, 5], "full").length, 4);
    a.eq(G.correlate([1, 2, 3], [4, 5], "valid").length, 2);
    a.ok(G.welch(sig, { nperseg: 32 }).pxx.length === 17);
    const hil = G.hilbert(sig);
    a.eq(hil.re.length, 64);
    const gz = G.goertzel(sig, 2 / 64, 1);
    a.ok(Number.isFinite(gz.re) && Number.isFinite(gz.im));

    const bt = new Float64Array(100), by = new Float64Array(100);
    for (let i = 0; i < 100; i++) {
        bt[i] = i * 0.1;
        by[i] = (bt[i] % 2.0) < 0.2 ? -0.5 : 0.0;
    }
    const bls = G.bls(bt, by, [1.5, 2.0, 2.5], [0.15, 0.2]);
    a.eq(bls.best.period, 2.0);
    tr.hitN("edge", 16, "signal.filtersAndBls");
});

t.test("mathx.geo geodesy, Vincenty, geohash, polygons, and randomized round-trips", (a) => {
    const Geo = MX.geo;
    const rng = makeRng(5902);
    const iters = sanScale(140, 50);

    for (let i = 0; i < iters; i++) {
        const lat1 = (rng.float() - 0.5) * 120;
        const lon1 = (rng.float() - 0.5) * 300;
        const brng = rng.float() * 360;
        const dist = rng.range(1000, 500000);

        const dest = Geo.destination(lat1, lon1, brng, dist);
        a.near(Geo.haversine(lat1, lon1, dest.lat, dest.lon), dist, 1e-6);
        const bOut = Geo.bearing(lat1, lon1, dest.lat, dest.lon);
        a.ok(bOut >= 0 && bOut < 360);
        const mid = Geo.midpoint(lat1, lon1, dest.lat, dest.lon);
        a.near(Geo.haversine(lat1, lon1, mid.lat, mid.lon), dist / 2, 1e-4);

        const vd = Geo.vincentyDirect(lat1, lon1, brng, dist);
        const vi = Geo.vincenty(lat1, lon1, vd.lat, vd.lon);
        a.near(vi.distance, dist, 1e-4);

        const gh = Geo.geohashEncode(lat1, lon1, 8);
        const dec = Geo.geohashDecode(gh);
        a.ok(Math.abs(dec.lat - lat1) <= dec.latErr + 1e-9);
        a.ok(Math.abs(dec.lon - lon1) <= dec.lonErr + 1e-9);
        const nbrs = Geo.geohashNeighbors(gh);
        a.eq(typeof nbrs.e, "string");
        tr.hitN("random", 3, "mathx.geo");
    }

    const ct = Geo.crossTrack(0.5, 1.0, 0, 0, 0, 2);
    a.ok(Math.abs(ct.crossTrack) > 50000);
    const within = Geo.haversineWithin([0, 0.01, 5], [0, 0.01, 5], { lat: 0, lon: 0 }, 5000);
    a.eq(within.indices.length, 2);
    const ringLat = [0, 0, 1, 1], ringLon = [0, 1, 1, 0];
    a.eq(Geo.pointInPolygon(0.5, 0.5, ringLat, ringLon), true);
    a.eq(Geo.pointInPolygon(2, 2, ringLat, ringLon), false);
    a.deep(Array.from(Geo.pointInPolygon([0.5, 2], [0.5, 2], ringLat, ringLon)), [1, 0]);
    a.ok(Geo.polygonArea(ringLat, ringLon) > 1e10);
    tr.hitN("edge", 6, "mathx.geo.extra");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

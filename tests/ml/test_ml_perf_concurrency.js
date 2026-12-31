// covers: dyna:ml classical algorithms, SIMD/BLAS/tree/cluster optimizations, and nJobs concurrency
import { suite } from "../lib/kit.js";
import * as ml from "dyna:ml";

const t = suite("ml_perf_concurrency");

function makeRng(seed) {
    let s = seed >>> 0;
    return () => {
        s = (Math.imul(s, 1664525) + 1013904223) >>> 0;
        return s / 4294967296;
    };
}

function approx(a, b, tol = 1e-6) {
    return Math.abs(a - b) <= tol * (1 + Math.max(Math.abs(a), Math.abs(b)));
}

function flatToRows(X, rows, cols) {
    const out = new Array(rows);
    for (let i = 0; i < rows; i++) {
        const r = new Array(cols);
        for (let j = 0; j < cols; j++) r[j] = X[i * cols + j];
        out[i] = r;
    }
    return out;
}

t.test("LinearRegression: exact, collinear ridge, weighted, wide, CSR parity", async (a) => {
    // Bit-exact small linear fit
    const lr0 = await new ml.LinearRegression().fit([[0], [1], [2]], [1, 3, 5]);
    a.eq(lr0.coef[0], 2);
    a.eq(lr0.intercept, 1);

    // Wide p=140 full-rank regression (exercises blocked SYRK + blocked LDLT + zero-copy f64 predict)
    const rng = makeRng(101);
    const rows = 500, cols = 140;
    const X = new Float64Array(rows * cols);
    const trueW = new Float64Array(cols);
    for (let j = 0; j < cols; j++) trueW[j] = (rng() - 0.5) * 2;
    const y = new Float64Array(rows);
    for (let i = 0; i < rows; i++) {
        let s = 1.75;
        for (let j = 0; j < cols; j++) {
            const v = rng() * 2 - 1;
            X[i * cols + j] = v;
            s += v * trueW[j];
        }
        y[i] = s;
    }
    const lr = await new ml.LinearRegression().fit(X, y, rows, cols);
    a.ok(approx(lr.intercept, 1.75, 1e-8), "wide intercept");
    let maxErr = 0;
    for (let j = 0; j < cols; j++) maxErr = Math.max(maxErr, Math.abs(lr.coef[j] - trueW[j]));
    a.ok(maxErr < 1e-8, "wide coef maxErr=" + maxErr);

    const pArr = await lr.predict(X, rows, cols);
    const pF64 = await lr.predict(X, rows, cols, { as: "f64" });
    const pInto = new Float64Array(rows);
    await lr.predictInto(pInto, X, rows, cols);
    a.ok(pF64 instanceof Float64Array && pF64.length === rows, "f64 output");
    for (let i = 0; i < rows; i++) {
        a.ok(approx(pArr[i], y[i], 1e-8), "wide pred arr");
        a.eq(pArr[i], pF64[i], "arr === f64");
        a.eq(pArr[i], pInto[i], "arr === into");
    }

    // Collinear / singular feature column (col1 = 2*col0) triggers ridge fallback cleanly
    const Xc = [[1, 2, 1], [2, 4, 3], [3, 6, 2], [4, 8, 5], [5, 10, 4]];
    const yc = [3, 7, 8, 13, 14]; // exact 2*x0 + 1*x2
    const lrc = await new ml.LinearRegression().fit(Xc, yc);
    const pc = await lrc.predict(Xc);
    for (let i = 0; i < yc.length; i++) a.ok(approx(pc[i], yc[i], 1e-3), "collinear pred");

    // Weighted fit & CSR sparse parity
    const w = new Float64Array(rows);
    for (let i = 0; i < rows; i++) w[i] = 0.5 + (i % 5);
    const lrw = await new ml.LinearRegression().fit(X, y, rows, cols, { sampleWeight: w });
    a.ok(approx(lrw.intercept, 1.75, 1e-6), "weighted intercept");

    const Xs = new Float64Array(120 * 40);
    const ys = new Float64Array(120);
    for (let i = 0; i < 120; i++) {
        const c1 = (i * 7) % 40, c2 = (i * 13 + 3) % 40;
        Xs[i * 40 + c1] = 1.5;
        Xs[i * 40 + c2] = -0.8;
        ys[i] = 2.0 + 3.0 * Xs[i * 40 + c1] - 1.5 * Xs[i * 40 + c2];
    }
    const csr = await ml.CSR.fromDense(Xs, 120, 40);
    const ld = await new ml.LinearRegression().fit(Xs, ys, 120, 40);
    const ls = await new ml.LinearRegression().fit(csr, ys);
    const pd = await ld.predict(csr);
    const ps = await ls.predict(csr);
    for (let i = 0; i < 120; i++) a.ok(approx(pd[i], ps[i], 1e-5), "CSR vs dense linreg");
});

t.test("LogisticRegression: binary, multiclass, weighted, CSR parity", async (a) => {
    const rng = makeRng(202);
    const rows = 400, cols = 16;
    const X = new Float64Array(rows * cols);
    const y2 = new Float64Array(rows);
    const y4 = new Float64Array(rows);
    for (let i = 0; i < rows; i++) {
        let s0 = 0, s1 = 0;
        for (let j = 0; j < cols; j++) {
            const v = rng() * 2 - 1;
            X[i * cols + j] = v;
            if (j < 8) s0 += v; else s1 += v;
        }
        y2[i] = s0 > 0 ? 1 : 0;
        y4[i] = (s0 > 0 ? 2 : 0) + (s1 > 0 ? 1 : 0);
    }
    const m2 = await new ml.LogisticRegression({ maxIter: 400, C: 2.0 }).fit(X, y2, rows, cols);
    const p2 = await m2.predict(X, rows, cols);
    a.ok((await ml.accuracy(y2, p2)) > 0.95, "binary logreg acc");
    const pr2 = await m2.predictProba(X, rows, cols);
    a.eq(pr2.length, rows);
    a.ok(approx(pr2[0][0] + pr2[0][1], 1.0, 1e-12), "binary proba sums to 1");

    const m4 = await new ml.LogisticRegression({ maxIter: 400, C: 2.0 }).fit(X, y4, rows, cols);
    const p4 = await m4.predict(X, rows, cols);
    a.ok((await ml.accuracy(y4, p4)) > 0.9, "4-class logreg acc");
    const csr = await ml.CSR.fromDense(X, rows, cols);
    const m4s = await new ml.LogisticRegression({ maxIter: 400, C: 2.0 }).fit(csr, y4);
    const prDense = await m4.predictProba(flatToRows(X, rows, cols));
    const prSparse = await m4s.predictProba(csr);
    for (let i = 0; i < 20; i++)
        for (let c = 0; c < 4; c++)
            a.ok(approx(prDense[i][c], prSparse[i][c], 1e-6), "multiclass CSR proba parity");
});

t.test("PCA: Householder+QL eigensolver, rank-deficient, wide, reconstruction", async (a) => {
    const rng = makeRng(303);
    // Test cols=1, 2, 32, 96 including rank-deficient / constant features
    for (const [rows, cols, nc] of [[40, 1, 1], [60, 2, 2], [200, 32, 8], [240, 96, 12]]) {
        const X = new Float64Array(rows * cols);
        // Generate rank-min(cols,6) signal + tiny noise
        const r = Math.min(cols, 6);
        const basis = new Float64Array(r * cols);
        for (let i = 0; i < r * cols; i++) basis[i] = rng() - 0.5;
        for (let i = 0; i < rows; i++) {
            for (let k = 0; k < r; k++) {
                const coeff = (rng() - 0.5) * (10 / (k + 1));
                for (let j = 0; j < cols; j++) X[i * cols + j] += coeff * basis[k * cols + j];
            }
            if (cols > 4) X[i * cols + cols - 1] = 42.0; // constant feature
        }
        const pca = await new ml.PCA(nc).fit(X, rows, cols);
        const ev = pca.explainedVariance;
        const evr = pca.explainedVarianceRatio;
        a.eq(ev.length, nc);
        for (let k = 1; k < nc; k++) a.ok(ev[k - 1] >= ev[k] - 1e-10, "eigenvalues descending");
        const sumRatio = evr.reduce((s, v) => s + v, 0);
        a.ok(sumRatio >= 0.999 && sumRatio <= 1.0 + 1e-9, "explainedVarianceRatio=" + sumRatio);

        // Components must be orthonormal
        const comp = pca.components;
        for (let i = 0; i < Math.min(nc, 6); i++) {
            for (let j = i; j < Math.min(nc, 6); j++) {
                let d = 0;
                for (let c = 0; c < cols; c++) d += comp[i][c] * comp[j][c];
                a.ok(approx(d, i === j ? 1.0 : 0.0, 1e-9), "orthonormal comp " + i + "," + j);
            }
        }

        const Z = await pca.transform(X, rows, cols);
        const Zinto = new Float64Array(rows * nc);
        await pca.transformInto(Zinto, X, rows, cols);
        for (let i = 0; i < rows * nc; i++) a.ok(approx(Z[i], Zinto[i], 1e-12), "transformInto parity");

        const Xhat = await pca.inverseTransform(Z, rows, nc);
        let mse = 0;
        for (let i = 0; i < rows * cols; i++) {
            const d = X[i] - Xhat[i];
            mse += d * d;
        }
        mse /= rows * cols;
        a.ok(mse < 1e-8, "PCA low-rank reconstruction mse=" + mse);
    }
});

t.test("GaussianNB, StandardScaler, MinMaxScaler, imputeMean, dropMissing", async (a) => {
    const rng = makeRng(404);
    const rows = 300, cols = 12;
    const X = new Float64Array(rows * cols);
    const y = new Float64Array(rows);
    for (let i = 0; i < rows; i++) {
        const cls = i % 3;
        y[i] = cls * 10;
        for (let j = 0; j < cols; j++) {
            // Huge mean offset to test shifted two-pass variance accuracy
            X[i * cols + j] = 1e7 + cls * 4.0 + (rng() - 0.5) * 0.5;
        }
    }
    const nb = await new ml.GaussianNB().fit(X, y, rows, cols);
    const pred = await nb.predict(X, rows, cols);
    a.ok((await ml.accuracy(y, pred)) > 0.99, "shifted GaussianNB acc");
    const proba = await nb.predictProba(X, rows, cols);
    a.eq(proba.length, rows * 3);
    a.ok(approx(proba[0] + proba[1] + proba[2], 1.0, 1e-12), "NB proba sum");

    // StandardScaler & MinMaxScaler with constant column + inverseTransform
    const Xsc = new Float64Array(X);
    for (let i = 0; i < rows; i++) Xsc[i * cols] = 5.0;
    const ss = new ml.StandardScaler();
    const Zs = await ss.fitTransform(Xsc, rows, cols);
    const invS = await ss.inverseTransform(Zs, rows, cols);
    for (let i = 0; i < rows * cols; i++) a.ok(approx(invS[i], Xsc[i], 1e-5), "StandardScaler inverse");

    const mm = new ml.MinMaxScaler();
    const Zm = await mm.fitTransform(Xsc, rows, cols);
    const invM = await mm.inverseTransform(Zm, rows, cols);
    for (let i = 0; i < rows * cols; i++) a.ok(approx(invM[i], Xsc[i], 1e-5), "MinMaxScaler inverse");

    // dropMissing in-place compaction & imputeMean
    const Xm = [[1, 2], [NaN, 4], [5, 6], [7, Infinity], [9, 10]];
    const ym = [10, 20, 30, 40, 50];
    const dm = await ml.dropMissing(Xm, ym);
    a.eq(dm.X.length, 3);
    a.eq(dm.kept.length, 3);
    a.eq(dm.kept[0], 0);
    a.eq(dm.kept[1], 2);
    a.eq(dm.kept[2], 4);
    a.eq(dm.y[1], 30);
    const imp = await ml.imputeMean([[1, NaN], [3, 4], [5, 6]]);
    a.ok(approx(imp[0][1], 5.0, 1e-12), "imputeMean fills column mean");
});

t.test("KMeans (Hamerly), GaussianMixture (shifted zero-resp), DBScan (KD-tree + high-D)", async (a) => {
    const rng = makeRng(505);
    // 4 well-separated blobs at offset 1e6
    const rows = 400, cols = 8;
    const X = new Float64Array(rows * cols);
    for (let i = 0; i < rows; i++) {
        const c = i % 4;
        for (let j = 0; j < cols; j++) {
            X[i * cols + j] = 1e6 + c * 25.0 + (rng() - 0.5) * 0.8;
        }
    }
    const km1 = await new ml.KMeans(4, { seed: 7 }).fit(X, rows, cols);
    const km2 = await new ml.KMeans(4, { seed: 7 }).fit(X, rows, cols);
    a.eq(km1.inertia, km2.inertia, "KMeans deterministic inertia");
    const kp1 = await km1.predict(X, rows, cols, { as: "f64" });
    const kp2 = await km2.predict(X, rows, cols, { as: "f64" });
    for (let i = 0; i < rows; i++) a.eq(kp1[i], kp2[i], "KMeans deterministic labels");

    const gmm = await new ml.GaussianMixture(4, { seed: 7, maxIter: 60 }).fit(X, rows, cols);
    const gp = await gmm.predictProba(X, rows, cols);
    a.eq(gp.length, rows * 4);
    for (let i = 0; i < 20; i++) {
        const sum = gp[i * 4] + gp[i * 4 + 1] + gp[i * 4 + 2] + gp[i * 4 + 3];
        a.ok(approx(sum, 1.0, 1e-9), "GMM shifted proba sum");
    }
    a.ok(Number.isFinite(gmm.logLikelihood), "GMM finite logLik on 1e6 offset");

    // DBScan low-D (KD-tree) and high-D d=24 (2-pivot triangle pruning) + duplicates
    for (const d of [2, 8, 24]) {
        const n = 240;
        const Xd = new Float64Array(n * d);
        for (let i = 0; i < n; i++) {
            const c = i < 230 ? (i % 3) : 99; // 10 outliers
            for (let j = 0; j < d; j++) {
                Xd[i * d + j] = (c === 99) ? (500 + i * 10 + j) : (c * 20.0 + ((i % 2 === 0) ? 0.0 : (rng() - 0.5) * 0.1));
            }
        }
        const db1 = await new ml.DBScan(1.5, 4).fit(Xd, n, d);
        const db2 = await new ml.DBScan(1.5, 4).fit(Xd, n, d);
        a.eq(db1.nClusters, 3, "DBScan d=" + d + " finds 3 clusters");
        a.eq(db1.labels.join(","), db2.labels.join(","), "DBScan d=" + d + " deterministic");
        for (let i = 230; i < n; i++) a.eq(db1.labels[i], -1, "DBScan d=" + d + " noise");
    }
});

t.test("KNClassifier & KNRegressor: KD-tree, GEMM high-D, k>16 max-heap, zero-dist weights", async (a) => {
    const rng = makeRng(606);
    for (const [d, k] of [[4, 5], [16, 25], [40, 7]]) {
        const ntr = 300, nq = 60;
        const Xtr = new Float64Array(ntr * d), ytr = new Float64Array(ntr), yc = new Float64Array(ntr);
        for (let i = 0; i < ntr; i++) {
            const cls = i % 3;
            yc[i] = cls;
            ytr[i] = cls * 10.0;
            for (let j = 0; j < d; j++) Xtr[i * d + j] = cls * 10.0 + (rng() - 0.5) * 0.4;
        }
        const Xq = new Float64Array(nq * d), yq = new Float64Array(nq);
        for (let i = 0; i < nq; i++) {
            const cls = i % 3;
            yq[i] = cls;
            for (let j = 0; j < d; j++) Xq[i * d + j] = cls * 10.0 + (rng() - 0.5) * 0.4;
        }
        const clf = await new ml.KNClassifier(k, "distance").fit(Xtr, yc, ntr, d);
        const pc = await clf.predict(Xq, nq, d);
        a.eq(await ml.accuracy(yq, pc), 1.0, `KNN clf d=${d} k=${k} acc=1`);
        // Exact zero-distance query should return exact training label
        const exactPred = await clf.predict([Array.from(Xtr.subarray(0, d))]);
        a.eq(exactPred[0], yc[0], `KNN exact zero-dist match d=${d}`);

        const reg = await new ml.KNRegressor(k, "distance").fit(Xtr, ytr, ntr, d);
        const pr = await reg.predict(Xq, nq, d, { as: "f64" });
        const prInto = new Float64Array(nq);
        await reg.predictInto(prInto, Xq, nq, d);
        for (let i = 0; i < nq; i++) {
            a.ok(approx(pr[i], yq[i] * 10.0, 1e-6), `KNN reg d=${d} k=${k}`);
            a.eq(pr[i], prInto[i], "KNN predictInto parity");
        }
    }
});

t.test("SVC: linear, rbf, poly, OvR 4-class parallel determinism, CSR predict", async (a) => {
    const rng = makeRng(707);
    const n = 240, d = 8;
    const X = new Float64Array(n * d), y2 = new Float64Array(n), y4 = new Float64Array(n);
    for (let i = 0; i < n; i++) {
        const c = i % 4;
        y4[i] = c;
        y2[i] = c >= 2 ? 1 : 0;
        for (let j = 0; j < d; j++) {
            const center = (j === c || j === c + 4) ? 2.5 : -0.5;
            X[i * d + j] = center + (rng() - 0.5) * 1.2;
        }
    }
    for (const kernel of ["linear", "rbf", "poly"]) {
        const s1 = await new ml.SVC({ kernel, C: 2.0, degree: 3 }).fit(X, y2, n, d);
        const p1 = await s1.predict(X, n, d);
        a.ok((await ml.accuracy(y2, p1)) > 0.9, `SVC ${kernel} binary acc`);
        const df = await s1.decisionFunction(X, n, d);
        a.eq(df.length, n);
        const csr = await ml.CSR.fromDense(X, n, d);
        const ps = await s1.predict(csr);
        a.eq(p1.join(","), ps.join(","), `SVC ${kernel} CSR predict parity`);
    }
    // 4-class OvR parallel determinism
    const ovr1 = await new ml.SVC({ kernel: "rbf", C: 2.0 }).fit(X, y4, n, d);
    const ovr2 = await new ml.SVC({ kernel: "rbf", C: 2.0 }).fit(X, y4, n, d);
    const po1 = await ovr1.predict(X, n, d);
    const po2 = await ovr2.predict(X, n, d);
    a.ok((await ml.accuracy(y4, po1)) > 0.9, "SVC OvR 4-class acc");
    a.eq(po1.join(","), po2.join(","), "SVC OvR parallel deterministic");
});

t.test("Trees, RandomForest, GBDT, XGB: exact/hist, missing NaN, alpha/lambda, persistence", async (a) => {
    const rng = makeRng(808);
    const n = 500, d = 10;
    const X = new Float64Array(n * d), yr = new Float64Array(n), yc = new Float64Array(n), ym = new Float64Array(n);
    for (let i = 0; i < n; i++) {
        let s = 0;
        for (let j = 0; j < d; j++) {
            const v = rng() * 4 - 2;
            X[i * d + j] = v;
            s += (j < 3 ? (j + 1) * v : 0.05 * v);
        }
        yr[i] = s + (rng() - 0.5) * 0.1;
        yc[i] = s > 0 ? 1 : 0;
        ym[i] = s < -1.2 ? 0 : (s > 1.2 ? 2 : 1);
    }

    // Parallel RF determinism (exact & hist)
    for (const maxBins of [0, 32, 255]) {
        const rf1 = await new ml.RandomForestClassifier({ nEstimators: 16, maxDepth: 6, maxBins, seed: 42 }).fit(X, ym, n, d);
        const rf2 = await new ml.RandomForestClassifier({ nEstimators: 16, maxDepth: 6, maxBins, seed: 42 }).fit(X, ym, n, d);
        const p1 = await rf1.predict(X, n, d);
        const p2 = await rf2.predict(X, n, d);
        a.eq(p1.join(","), p2.join(","), `RF clf maxBins=${maxBins} deterministic`);
        a.ok((await ml.accuracy(ym, p1)) > 0.85, `RF clf maxBins=${maxBins} acc`);
        const leaf = await rf1.apply(X, n, d);
        a.eq(leaf.length, n);
    }

    // GBDT & XGB (including missing NaN + alpha/lambda + earlyStoppingRounds)
    const gb = await new ml.GradientBoostingRegressor({ nEstimators: 25, maxDepth: 4, seed: 1 }).fit(X, yr, n, d);
    a.ok((await ml.r2Score(yr, await gb.predict(X, n, d))) > 0.9, "GBDT reg R2");

    const Xnan = new Float64Array(X);
    for (let i = 0; i < n; i += 17) Xnan[i * d + (i % d)] = NaN;
    const xgb = await new ml.XGBRegressor({
        nEstimators: 30, maxDepth: 4, alpha: 0.2, lambda: 1.5,
        earlyStoppingRounds: 5, validationFraction: 0.2, seed: 1,
    }).fit(Xnan, yr, n, d);
    const px = await xgb.predict(Xnan, n, d);
    a.ok((await ml.r2Score(yr, px)) > 0.85, "XGB NaN + L1/L2 + earlyStop R2");

    const xgbc = await new ml.XGBClassifier({ nEstimators: 20, maxDepth: 4, seed: 1 }).fit(Xnan, ym, n, d);
    a.ok((await ml.accuracy(ym, await xgbc.predict(Xnan, n, d))) > 0.85, "XGB multiclass NaN acc");
});

t.test("Metrics (radix rocAuc/avgPrec with ties + large parallel reductions) & parallel CSR", async (a) => {
    // Exact O(n^2) oracle check for rocAuc with heavy ties & negative scores & -0.0
    const yt = [0, 1, 0, 1, 1, 0, 1, 0, 1, 0, 1, 0];
    const ys = [-2.5, -0.0, 0.0, 0.5, 0.5, 0.5, 1.0, -2.5, 2.0, 1.0, 2.0, -1.0];
    let conc = 0, pairs = 0;
    for (let i = 0; i < yt.length; i++) {
        if (yt[i] !== 1) continue;
        for (let j = 0; j < yt.length; j++) {
            if (yt[j] === 1) continue;
            pairs++;
            if (ys[i] > ys[j]) conc += 1;
            else if (ys[i] === ys[j]) conc += 0.5;
        }
    }
    const wantAuc = conc / pairs;
    a.ok(approx(await ml.rocAuc(yt, ys), wantAuc, 1e-12), "rocAuc ties + -0.0 oracle");

    // Large n=150000 exercises parallel reductions & radix sort (> 131072)
    const rng = makeRng(909);
    const N = 150000;
    const yTrue = new Float64Array(N), yPred = new Float64Array(N), yScore = new Float64Array(N);
    let mseRef = 0, maeRef = 0, accRef = 0;
    for (let i = 0; i < N; i++) {
        const b = i & 1;
        yTrue[i] = b;
        const p = (rng() < 0.8) ? b : (1 - b);
        yPred[i] = p;
        yScore[i] = b ? (0.7 + rng() * 0.3) : (rng() * 0.5);
        const d = b - p;
        mseRef += d * d;
        maeRef += Math.abs(d);
        if (b === p) accRef++;
    }
    a.ok(approx(await ml.meanSquaredError(yTrue, yPred), mseRef / N, 1e-12), "parallel MSE");
    a.ok(approx(await ml.meanAbsoluteError(yTrue, yPred), maeRef / N, 1e-12), "parallel MAE");
    a.ok(approx(await ml.accuracy(yTrue, yPred), accRef / N, 1e-12), "parallel accuracy");
    a.ok((await ml.f1(yTrue, yPred)) > 0.75, "parallel f1");
    a.ok((await ml.matthewsCorrcoef(yTrue, yPred)) > 0.5, "parallel MCC");
    a.ok((await ml.rocAuc(yTrue, yScore)) > 0.99, "radix rocAuc N=150k");
    a.ok((await ml.averagePrecision(yTrue, yScore)) > 0.99, "radix avgPrec N=150k");

    // Large parallel CSR.fromDense -> toDense round-trip (> 131072 cells)
    const R = 400, C = 400;
    const dense = new Float64Array(R * C);
    for (let i = 0; i < R; i++) {
        dense[i * C + ((i * 7) % C)] = (i + 1) * 0.5;
        dense[i * C + ((i * 19 + 5) % C)] = -2.25;
    }
    const csr = await ml.CSR.fromDense(dense, R, C);
    a.eq(csr.rows, R);
    a.eq(csr.cols, C);
    const back = await csr.toDense();
    a.eq(back.length, R);
    a.eq(back[10][(10 * 7) % C], 5.5);
    a.eq(back[10][(10 * 19 + 5) % C], -2.25);
});

t.test("crossValScore, gridSearch, randomSearch: true nJobs concurrency, determinism, error cleanup", async (a) => {
    const rng = makeRng(1001);
    const rows = 200, cols = 6;
    const X = new Float64Array(rows * cols), y = new Float64Array(rows);
    for (let i = 0; i < rows; i++) {
        let s = 0;
        for (let j = 0; j < cols; j++) {
            const v = rng() * 2 - 1;
            X[i * cols + j] = v;
            s += (j + 1) * v;
        }
        y[i] = s > 0 ? 1 : 0;
    }

    // 1. Exact parity between nJobs=1, 2, 4, 8, 2.5
    const cv1 = await ml.crossValScore(() => new ml.LogisticRegression({ maxIter: 120 }), X, y, { k: 4, seed: 3, shuffle: true, nJobs: 1 });
    const cv4 = await ml.crossValScore(() => new ml.LogisticRegression({ maxIter: 120 }), X, y, { k: 4, seed: 3, shuffle: true, nJobs: 4 });
    const cv25 = await ml.crossValScore(() => new ml.LogisticRegression({ maxIter: 120 }), X, y, { k: 4, seed: 3, shuffle: true, nJobs: 2.5 });
    a.eq(cv1.join(","), cv4.join(","), "crossValScore nJobs=1 vs nJobs=4 bit-identical");
    a.eq(cv1.join(","), cv25.join(","), "crossValScore nJobs=1 vs nJobs=2.5 bit-identical");

    // 2. Prove TRUE concurrent in-flight execution when nJobs=4 vs sequential when nJobs=1
    async function measureMaxInFlight(nJobs) {
        let cur = 0, peak = 0, closes = 0;
        const progress = [];
        const scores = await ml.crossValScore(() => ({
            async fit() {
                cur++;
                if (cur > peak) peak = cur;
                await new Promise((r) => setTimeout(r, 15));
                cur--;
            },
            async predict(Xte) { return Xte.map(() => 1); },
            close() { closes++; },
        }), X, y, {
            k: 4,
            nJobs,
            onProgress(p) { progress.push(`${p.done}/${p.total}`); },
        });
        return { peak, closes, progress, scores };
    }
    const seq = await measureMaxInFlight(1);
    const par = await measureMaxInFlight(4);
    a.eq(seq.peak, 1, "nJobs=1 runs sequentially (peak=1)");
    a.eq(par.peak, 4, "nJobs=4 runs all 4 folds concurrently (peak=4)");
    a.eq(par.closes, 4, "close() called for every fold");
    a.eq(par.progress.join(","), "1/4,2/4,3/4,4/4", "onProgress deterministic order");

    // 3. gridSearch & randomSearch parity across nJobs=1 and nJobs=4 (including k < nJobs cross-candidate waves!)
    const grid = { C: [0.1, 1.0, 5.0], maxIter: [40, 120] };
    const prog1 = [], prog4 = [];
    const gs1 = await ml.gridSearch((p) => new ml.LogisticRegression(p), X, y, grid, {
        k: 2, seed: 5, shuffle: true, nJobs: 1, onProgress: (e) => prog1.push(e.done),
    });
    const gs4 = await ml.gridSearch((p) => new ml.LogisticRegression(p), X, y, grid, {
        k: 2, seed: 5, shuffle: true, nJobs: 4, onProgress: (e) => prog4.push(e.done),
    });
    a.eq(gs1.bestScore, gs4.bestScore, "gridSearch bestScore parity");
    a.eq(gs1.results.length, gs4.results.length);
    for (let i = 0; i < gs1.results.length; i++) {
        a.eq(gs1.results[i].mean, gs4.results[i].mean, "gridSearch result " + i + " parity");
    }
    a.eq(prog1.join(","), prog4.join(","), "gridSearch onProgress order parity");

    const rs1 = await ml.randomSearch((p) => new ml.LogisticRegression(p), X, y, grid, { k: 3, nIter: 4, seed: 9, nJobs: 1 });
    const rs4 = await ml.randomSearch((p) => new ml.LogisticRegression(p), X, y, grid, { k: 3, nIter: 4, seed: 9, nJobs: 4 });
    a.eq(rs1.bestScore, rs4.bestScore, "randomSearch seed determinism across nJobs");
    a.eq(rs1.best.C, rs4.best.C, "randomSearch best params parity");

    // 4. Mid-wave rejection cleanup: slot 1 rejects while slots 0, 2, 3 are in flight
    let settled = 0;
    let errMsg = "";
    try {
        let idx = 0;
        await ml.crossValScore(() => {
            const id = idx++;
            return {
                async fit() {
                    await new Promise((r) => setTimeout(r, id === 1 ? 5 : 20));
                    settled++;
                    if (id === 1) throw new Error("boom_fold_1");
                },
                predict(Xte) { return Xte.map(() => 0); },
            };
        }, X, y, { k: 4, nJobs: 4 });
    } catch (e) {
        errMsg = e.message;
    }
    a.eq(errMsg, "boom_fold_1", "mid-wave fit rejection propagates first error");
    a.eq(settled, 4, "all launched in-flight promises awaited before returning");
    a.eq(ml.threadStats().live, 0, "zero leaked threads after mid-wave rejection");
});

t.test("Multi-model concurrent Promise.all stress + zero leaked threads", async (a) => {
    const rng = makeRng(2026);
    const n = 300, d = 12;
    const X = new Float64Array(n * d), yr = new Float64Array(n), yc = new Float64Array(n);
    for (let i = 0; i < n; i++) {
        let s = 0;
        for (let j = 0; j < d; j++) {
            const v = rng() * 2 - 1;
            X[i * d + j] = v;
            s += (j + 1) * v;
        }
        yr[i] = s;
        yc[i] = s > 0 ? 1 : 0;
    }
    const Xrows = flatToRows(X, n, d);

    const results = await Promise.all([
        new ml.LinearRegression().fit(X, yr, n, d).then((m) => m.predict(X, n, d)),
        new ml.LogisticRegression({ maxIter: 100 }).fit(X, yc, n, d).then((m) => m.predictProba(X, n, d)),
        new ml.PCA(4).fitTransform(X, n, d),
        new ml.GaussianNB().fit(X, yc, n, d).then((m) => m.predict(X, n, d)),
        new ml.KMeans(4, { seed: 1 }).fit(X, n, d).then((m) => m.predict(X, n, d)),
        new ml.GaussianMixture(3, { seed: 1, maxIter: 20 }).fit(X, n, d).then((m) => m.predictProba(X, n, d)),
        new ml.DBScan(2.5, 3).fit(X, n, d).then((m) => m.labels),
        new ml.KNClassifier(5).fit(X, yc, n, d).then((m) => m.predict(X, n, d)),
        new ml.SVC({ kernel: "rbf", C: 1.0 }).fit(X, yc, n, d).then((m) => m.predict(X, n, d)),
        new ml.RandomForestClassifier({ nEstimators: 12, maxDepth: 5, seed: 1 }).fit(X, yc, n, d).then((m) => m.predict(X, n, d)),
        new ml.RandomForestRegressor({ nEstimators: 12, maxDepth: 5, maxBins: 32, seed: 1 }).fit(X, yr, n, d).then((m) => m.predict(X, n, d)),
        new ml.GradientBoostingRegressor({ nEstimators: 12, maxDepth: 3, seed: 1 }).fit(X, yr, n, d).then((m) => m.predict(X, n, d)),
        new ml.XGBClassifier({ nEstimators: 12, maxDepth: 3, seed: 1 }).fit(X, yc, n, d).then((m) => m.predict(X, n, d)),
        new ml.StandardScaler().fitTransform(Xrows),
        ml.crossValScore(() => new ml.LinearRegression(), X, yr, { k: 4, nJobs: 4, scoring: (yt, yp) => ml.r2Score(yt, yp) }),
        ml.gridSearch((p) => new ml.LogisticRegression(p), X, yc, { C: [0.5, 2.0] }, { k: 3, nJobs: 4 }),
    ]);
    a.eq(results.length, 16);
    a.eq(results[0].length, n);
    a.eq(results[14].length, 4);
    a.eq(results[15].results.length, 2);
    a.eq(ml.threadStats().live, 0, "zero leaked ML threads after 16-way concurrent stress");
});

await t.run();

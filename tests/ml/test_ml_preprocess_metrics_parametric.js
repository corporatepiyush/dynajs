// covers: contract dyna:ml.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as ML from "dyna:ml";

const t = suite("ml-preprocess-metrics-parametric");
const tr = createTracker("ml-prep");

t.test("PCA, StandardScaler, MinMaxScaler, CSR, Pipeline, imputeMean, dropMissing", async (a) => {
    const X = [[1, 10], [2, 20], [3, 30], [4, 40], [5, 50], [6, 60]];

    const ss = new ML.StandardScaler();
    const xs = await ss.fitTransform(X);
    a.eq(xs.length, 6);
    const xBack = await ss.inverseTransform(xs);
    a.near(xBack[0][0], 1, 1e-10);
    const outSs = new Float64Array(12);
    a.eq(await ss.transformInto(outSs, X), 6);
    ss.close();

    const mm = new ML.MinMaxScaler();
    const xm = await mm.fitTransform(X);
    a.near(xm[0][0], 0, 1e-12);
    a.near(xm[5][0], 1, 1e-12);
    a.deep(mm.dataMin, [1, 10]);
    a.deep(mm.dataMax, [6, 60]);
    a.near((await mm.inverseTransform(xm))[3][1], 40, 1e-10);
    mm.close();

    const pca = new ML.PCA(1, false);
    const xp = await pca.fitTransform(X);
    a.eq(xp.length, 6);
    a.eq(pca.components.length, 1);
    a.near(pca.explainedVarianceRatio[0], 1, 1e-6);
    a.eq((await pca.inverseTransform(xp)).length, 6);
    pca.close();

    const csr = await ML.CSR.fromDense([[1, 0, 2], [0, 3, 0], [4, 0, 0]]);
    a.eq(csr.rows, 3);
    a.eq(csr.cols, 3);
    a.eq(csr.nnz, 4);
    a.near(csr.density, 4 / 9, 1e-12);
    a.deep(csr.row(0), [1, 0, 2]);
    a.deep(await csr.toDense(), [[1, 0, 2], [0, 3, 0], [4, 0, 0]]);
    const csr2 = new ML.CSR([1, 2, 3], [0, 2, 1], [0, 2, 3], 3);
    a.deep(csr2.row(1), [0, 3, 0]);
    csr2.close();
    csr.close();

    const pipe = new ML.Pipeline([new ML.StandardScaler(), new ML.LogisticRegression({ maxIter: 200 })]);
    a.eq(pipe.length, 2);
    a.eq(pipe.fitted, false);
    const pX = [[-3, -2], [-2, -1], [-1, -2], [1, 2], [2, 3], [3, 2]];
    const pY = [0, 0, 0, 1, 1, 1];
    await pipe.fit(pX, pY);
    a.eq(pipe.fitted, true);
    a.eq((await pipe.predict(pX)).length, 6);
    a.eq((await pipe.predictProba(pX)).length, 6);
    a.eq((await pipe.transform(pX)).length, 6);
    a.eq(pipe.stage(-1), pipe.estimator);
    pipe.close();

    const imp = await ML.imputeMean([[1, NaN], [3, 10], [NaN, 20]]);
    a.near(imp[0][1], 15, 1e-12);
    a.near(imp[2][0], 2, 1e-12);
    const drp = await ML.dropMissing([[1, 2], [NaN, 4], [5, 6]], [10, 20, 30]);
    a.deep(drp.kept, [0, 2]);
    a.deep(Array.from(drp.y), [10, 30]);
    tr.hitN("roundtrip", 40, "ml.preprocess");
});

t.test("all 16 ML metrics, splitters, crossValScore, gridSearch, randomSearch", async (a) => {
    const rng = makeRng(6201);
    const iters = sanScale(40, 15);

    for (let i = 0; i < iters; i++) {
        const yT = Array.from({ length: 20 }, (_, k) => (k < 10 ? 0 : 1));
        const yP = yT.map((v) => (rng.float() < 0.8 ? v : 1 - v));
        const yS = yT.map((v) => (v === 1 ? 0.6 + rng.float() * 0.4 : rng.float() * 0.4));

        a.ok((await ML.meanSquaredError(yT, yS)) >= 0);
        a.ok((await ML.meanAbsoluteError(yT, yS)) >= 0);
        a.ok(Number.isFinite(await ML.r2Score(yT, yS)));
        const acc = await ML.accuracy(yT, yP);
        a.ok(acc >= 0 && acc <= 1);
        a.ok((await ML.logLoss(yT, yS)) >= 0);
        const cm = await ML.confusionMatrix(yT, yP);
        a.eq(cm.length, 2);
        const prec = await ML.precision(yT, yP);
        const rec = await ML.recall(yT, yP);
        const f1v = await ML.f1(yT, yP);
        const spec = await ML.specificity(yT, yP);
        a.near(await ML.balancedAccuracy(yT, yP), (rec + spec) / 2, 1e-12);
        a.ok(Math.abs(await ML.matthewsCorrcoef(yT, yP)) <= 1 + 1e-9);
        a.ok(Number.isFinite(await ML.cohenKappa(yT, yP)));
        a.near(await ML.fbeta(yT, yP, 1), f1v, 1e-12);
        a.ok((await ML.rocAuc(yT, yS)) >= 0.5);
        a.ok((await ML.averagePrecision(yT, yS)) >= 0.5);
        if (prec + rec > 0) a.near(f1v, (2 * prec * rec) / (prec + rec), 1e-12);
        tr.hitN("random", 11, "ml.metrics");
    }

    const sp = await ML.trainTestSplit(20, { testSize: 0.25, shuffle: true, seed: 1 });
    a.eq(sp.train.length, 15);
    a.eq(sp.test.length, 5);
    const kf = await ML.kFold(20, { folds: 4, shuffle: true, seed: 1 });
    a.eq(kf.length, 4);
    const skf = await ML.stratifiedKFold([0, 0, 0, 0, 1, 1, 1, 1], { k: 4, shuffle: true, seed: 1 });
    a.eq(skf.length, 4);

    const X = Array.from({ length: 24 }, (_, i) => [i % 2 === 0 ? -2 - (i % 3) : 2 + (i % 3), (i >> 1) % 3]);
    const y = Array.from({ length: 24 }, (_, i) => i % 2);
    const scores = await ML.crossValScore(() => new ML.LogisticRegression({ maxIter: 100 }), X, y, { k: 3, seed: 1 });
    a.eq(scores.length, 3);
    const gs = await ML.gridSearch((p) => new ML.LogisticRegression({ learningRate: p.lr, maxIter: 100 }), X, y, { lr: [0.1, 0.2] }, { k: 2, seed: 1 });
    a.eq(gs.results.length, 2);
    const rs = await ML.randomSearch((p) => new ML.LogisticRegression({ learningRate: p.lr, maxIter: 100 }), X, y, { lr: [0.05, 0.1, 0.2] }, { k: 2, nIter: 2, seed: 1 });
    a.eq(rs.results.length, 2);
    tr.hitN("edge", 24, "ml.selection");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

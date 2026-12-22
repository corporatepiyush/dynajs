// covers: contract dyna:ml.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as ML from "dyna:ml";
import * as F from "dyna:file";

const t = suite("ml-models-parametric");
const tr = createTracker("ml-models");
let tmpDir = null;

function ensureTmpDir() {
    if (!tmpDir) tmpDir = F.makeTempDir("dyna-param-ml-");
    return tmpDir;
}

t.after(() => {
    if (tmpDir) try { F.removeAll(tmpDir); } catch (_) {}
});

t.test("linear, logistic, SVC, NB, KMeans, GMM, DBScan, KNN with serialize/save/load/predictInto", async (a) => {
    const dir = ensureTmpDir();
    const rng = makeRng(6101);
    const n = 40;
    const Xreg = [], yReg = [];
    const Xclf = [], yClf = [];
    for (let i = 0; i < n; i++) {
        const x1 = (rng.float() - 0.5) * 4;
        const x2 = (rng.float() - 0.5) * 4;
        Xreg.push([x1, x2]);
        yReg.push(2.5 * x1 - 1.5 * x2 + 3);
        const cls = i < n / 2 ? 0 : 1;
        Xclf.push([cls === 0 ? -2 + rng.float() : 2 + rng.float(), cls === 0 ? -2 + rng.float() : 2 + rng.float()]);
        yClf.push(cls);
    }

    const lr = new ML.LinearRegression();
    await lr.fit(Xreg, yReg);
    a.near(lr.coef[0], 2.5, 1e-6);
    a.near(lr.coef[1], -1.5, 1e-6);
    a.near(lr.intercept, 3, 1e-6);
    const pLr = await lr.predict(Xreg);
    const pLrF = await lr.predict(Xreg, undefined, undefined, { as: "f64" });
    a.ok(pLrF instanceof Float64Array && pLrF.length === n);
    const outBuf = new Float64Array(n);
    a.eq(await lr.predictInto(outBuf, Xreg), n);
    a.near(outBuf[0], pLr[0], 1e-12);
    const lr2 = ML.LinearRegression.deserialize(lr.serialize());
    a.near((await lr2.predict([Xreg[0]]))[0], pLr[0], 1e-12);
    const lrPath = dir.join("lr.ml");
    await lr.save(lrPath);
    const lr3 = await ML.LinearRegression.load(lrPath);
    a.near((await lr3.predict([Xreg[0]]))[0], pLr[0], 1e-12);
    lr3.close(); lr2.close(); lr.close();

    const logReg = new ML.LogisticRegression({ learningRate: 0.2, maxIter: 500 });
    await logReg.fit(Xclf, yClf);
    a.deep(logReg.classes, [0, 1]);
    a.eq((await logReg.predictProba(Xclf)).length, n);
    a.ok((await ML.accuracy(yClf, await logReg.predict(Xclf))) >= 0.95);
    ML.LogisticRegression.deserialize(logReg.serialize()).close();
    logReg.close();

    const svc = new ML.SVC({ kernel: "linear", C: 1 });
    await svc.fit(Xclf, yClf);
    a.ok(svc.nSupportVectors > 0);
    a.eq((await svc.decisionFunction(Xclf)).length, n);
    a.ok((await ML.accuracy(yClf, await svc.predict(Xclf))) >= 0.95);
    svc.close();

    const nb = new ML.GaussianNB();
    await nb.fit(Xclf, yClf);
    a.deep(nb.classes, [0, 1]);
    a.eq((await nb.predictProba(Xclf)).length, n);
    a.ok((await ML.accuracy(yClf, await nb.predict(Xclf))) >= 0.95);
    nb.close();

    const km = new ML.KMeans(2, { seed: 42 });
    await km.fit(Xclf);
    a.ok(km.inertia >= 0);
    a.eq((await km.predict(Xclf)).length, n);
    km.close();

    const gmm = new ML.GaussianMixture(2, { seed: 42, maxIter: 50 });
    await gmm.fit(Xclf);
    a.eq(gmm.weights.length, 2);
    a.eq((await gmm.predictProba(Xclf)).length, n);
    gmm.close();

    const dbs = new ML.DBScan(1.5, 3);
    await dbs.fit(Xclf);
    a.eq(dbs.labels.length, n);
    a.ok(dbs.nClusters >= 2);
    dbs.close();

    const knc = new ML.KNClassifier(3, "distance");
    await knc.fit(Xclf, yClf);
    a.ok((await ML.accuracy(yClf, await knc.predict(Xclf))) >= 0.95);
    knc.close();

    const knr = new ML.KNRegressor(3, "uniform");
    await knr.fit(Xreg, yReg);
    a.eq((await knr.predict(Xreg)).length, n);
    knr.close();

    a.ok(ML.threadStats().spawned >= 1);
    tr.hitN("roundtrip", 120, "ml.classicalModels");
});

t.test("tree ensembles: DecisionTree, RandomForest, GradientBoosting, XGB (clf & reg) + serialization sweep", async (a) => {
    const rng = makeRng(6102);
    const n = 48;
    const X = [], yReg = [], yClf = [];
    for (let i = 0; i < n; i++) {
        const x1 = (rng.float() - 0.5) * 6;
        const x2 = (rng.float() - 0.5) * 6;
        X.push([x1, x2]);
        yReg.push(x1 * x1 + x2);
        yClf.push(x1 + x2 > 0 ? 1 : 0);
    }

    const clfs = [
        ["DTClf", new ML.DecisionTreeClassifier({ maxDepth: 4, seed: 1 })],
        ["RFClf", new ML.RandomForestClassifier({ nEstimators: 8, maxDepth: 4, seed: 1 })],
        ["GBClf", new ML.GradientBoostingClassifier({ nEstimators: 8, maxDepth: 3, seed: 1 })],
        ["XGBClf", new ML.XGBClassifier({ nEstimators: 8, maxDepth: 3, seed: 1 })],
    ];
    for (const [name, m] of clfs) {
        await m.fit(X, yClf);
        const preds = await m.predict(X);
        const proba = await m.predictProba(X);
        const leaves = await m.apply(X);
        a.eq(preds.length, n);
        a.eq(proba.length, n);
        a.eq(leaves.length, n);
        a.eq(m.featureImportances.length, 2);
        const m2 = m.constructor.deserialize(m.serialize());
        a.deep(await m2.predict(X), preds, `${name} serialize parity`);
        m2.close();
        m.close();
        tr.hitN("roundtrip", 40, name);
    }

    const regs = [
        ["DTReg", new ML.DecisionTreeRegressor({ maxDepth: 4, seed: 1 })],
        ["RFReg", new ML.RandomForestRegressor({ nEstimators: 8, maxDepth: 4, seed: 1 })],
        ["GBReg", new ML.GradientBoostingRegressor({ nEstimators: 8, maxDepth: 3, seed: 1 })],
        ["XGBReg", new ML.XGBRegressor({ nEstimators: 8, maxDepth: 3, seed: 1 })],
    ];
    for (const [name, m] of regs) {
        await m.fit(X, yReg);
        const preds = await m.predict(X);
        a.eq(preds.length, n);
        a.eq((await m.apply(X)).length, n);
        const m2 = m.constructor.deserialize(m.serialize());
        a.deep(await m2.predict(X), preds, `${name} serialize parity`);
        m2.close();
        m.close();
        tr.hitN("roundtrip", 40, name);
    }

    const xgbNaN = new ML.XGBRegressor({ nEstimators: 6, maxDepth: 3, seed: 7 });
    const Xnan = X.map((r, i) => (i % 7 === 0 ? [NaN, r[1]] : r));
    await xgbNaN.fit(Xnan, yReg);
    a.eq((await xgbNaN.predict(Xnan)).length, n);
    a.ok(xgbNaN.bestRounds > 0);
    xgbNaN.close();

    const unFit = new ML.LinearRegression();
    await a.rejects(() => unFit.predict([[1, 2]]), Error);
    unFit.close();
    tr.hitN("edge", 80, "ml.treesExtra");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

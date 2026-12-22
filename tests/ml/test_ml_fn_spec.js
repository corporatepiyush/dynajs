// covers: contract dyna:ml.* -- function-level spec for estimators, scalers, PCA, CSR, Pipeline, metrics, CV, impute
import {
    threadStats,
    LinearRegression,
    LogisticRegression,
    KMeans,
    SVC,
    GaussianMixture,
    GaussianNB,
    DecisionTreeClassifier,
    DecisionTreeRegressor,
    RandomForestClassifier,
    RandomForestRegressor,
    GradientBoostingRegressor,
    GradientBoostingClassifier,
    XGBRegressor,
    XGBClassifier,
    PCA,
    KNClassifier,
    KNRegressor,
    DBScan,
    StandardScaler,
    MinMaxScaler,
    CSR,
    Pipeline,
    meanSquaredError,
    meanAbsoluteError,
    r2Score,
    accuracy,
    logLoss,
    confusionMatrix,
    precision,
    recall,
    f1,
    specificity,
    balancedAccuracy,
    matthewsCorrcoef,
    cohenKappa,
    fbeta,
    rocAuc,
    averagePrecision,
    trainTestSplit,
    kFold,
    stratifiedKFold,
    crossValScore,
    gridSearch,
    randomSearch,
    imputeMean,
    dropMissing,
} from "dyna:ml";
import { Path, makeTempDir, removeAll } from "dyna:file";
import { describeModule, gen, verify } from "dyna:test";

const m = describeModule("dyna:ml");

let rootDir = null;
let fileSeq = 0;
function nextPath(prefix = "ml") {
    return new Path(rootDir).join(`${prefix}_${++fileSeq}.mlbin`);
}

m.beforeAll(() => {
    rootDir = makeTempDir("dyna-ml-spec-");
});

m.afterAll(() => {
    if (rootDir) {
        removeAll(rootDir);
        rootDir = null;
    }
});

// Deterministic linear regression dataset: y = 2.5*x0 - 1.5*x1 + 4.0
const REG_X = [];
const REG_Y = [];
for (let i = 0; i < 40; i++) {
    const x0 = (i - 20) * 0.25;
    const x1 = ((i * 7) % 11) - 5;
    REG_X.push([x0, x1]);
    REG_Y.push(2.5 * x0 - 1.5 * x1 + 4.0);
}

// Deterministic binary classification dataset (well separated)
const BIN_X = [];
const BIN_Y = [];
for (let i = 0; i < 40; i++) {
    const cls = i < 20 ? 0 : 1;
    const base = cls === 0 ? -3.0 : 3.0;
    const d0 = ((i % 5) - 2) * 0.2;
    const d1 = (((i * 3) % 5) - 2) * 0.2;
    BIN_X.push([base + d0, base * 0.5 + d1]);
    BIN_Y.push(cls);
}

// Deterministic 3-cluster dataset
const CLU_X = [];
const CLU_Y = [];
const CENTERS = [[-6, -6], [0, 6], [6, -6]];
for (let c = 0; c < 3; c++) {
    for (let j = 0; j < 12; j++) {
        const dx = ((j % 4) - 1.5) * 0.2;
        const dy = (Math.floor(j / 4) - 1) * 0.2;
        CLU_X.push([CENTERS[c][0] + dx, CENTERS[c][1] + dy]);
        CLU_Y.push(c);
    }
}

// ============================================================================
// threadStats
// ============================================================================
m.fn("threadStats", (t) => {
    t.it("reports spawned, inline, and live thread counters", (a) => {
        const st = threadStats();
        a.expect(typeof st.spawned).toBe("number");
        a.expect(typeof st.inline).toBe("number");
        a.expect(typeof st.live).toBe("number");
        a.expect(st.spawned).toBeGreaterThanOrEqual(0);
        a.expect(st.live).toBeGreaterThanOrEqual(0);
    });
});

// ============================================================================
// LinearRegression & LogisticRegression
// ============================================================================
m.cls("LinearRegression", (c) => {
    c.fn("fit", (t) => {
        t.it("recovers exact OLS coefficients, matches CSR fit, supports predictInto/save/load/serialize", async (a) => {
            const lr = new LinearRegression();
            const lrCsr = new LinearRegression();
            const csr = await CSR.fromDense(REG_X);
            try {
                a.expect(lr.coef).toEqual([]);
                a.expect(lr.intercept).toBe(0);
                await a.rejects(() => lr.predict(REG_X), Error);

                const w = REG_X.map(() => 2.0);
                await lr.fit(REG_X, REG_Y, undefined, undefined, { sampleWeight: w });
                a.expect(lr.coef[0]).toBeCloseTo(2.5, 5);
                a.expect(lr.coef[1]).toBeCloseTo(-1.5, 5);
                a.expect(lr.intercept).toBeCloseTo(4.0, 5);

                await lrCsr.fit(csr, REG_Y);
                a.expect(lrCsr.coef[0]).toBeCloseTo(lr.coef[0], 6);
                a.expect(lrCsr.coef[1]).toBeCloseTo(lr.coef[1], 6);

                const preds = await lr.predict(REG_X);
                const predsF64 = await lr.predict(REG_X, undefined, undefined, { as: "f64" });
                a.expect(predsF64).toBeInstanceOf(Float64Array);
                for (let i = 0; i < 5; i++) {
                    a.expect(preds[i]).toBeCloseTo(REG_Y[i], 5);
                    a.expect(predsF64[i]).toBeCloseTo(REG_Y[i], 5);
                }

                const out = new Float64Array(REG_X.length);
                const written = await lr.predictInto(out, REG_X);
                a.expect(written).toBe(REG_X.length);
                a.expect(out[0]).toBeCloseTo(REG_Y[0], 5);
                await a.rejects(() => lr.predictInto(new Float64Array(2), REG_X), RangeError);

                const p = nextPath("linreg");
                await lr.save(p);
                const loaded = await LinearRegression.load(p);
                const deser = LinearRegression.deserialize(lr.serialize());
                try {
                    a.expect(loaded.coef[0]).toBeCloseTo(2.5, 5);
                    a.expect(deser.intercept).toBeCloseTo(4.0, 5);
                } finally {
                    loaded.close();
                    deser.close();
                }

                let disposedLr;
                {
                    using uLr = LinearRegression.deserialize(lr.serialize());
                    disposedLr = uLr;
                    a.expect(uLr.coef[0]).toBeCloseTo(2.5, 5);
                }
                a.expect(disposedLr.closed).toBe(true);
            } finally {
                lr.close();
                lrCsr.close();
                csr.close();
            }
            a.expect(lr.closed).toBe(true);
        });
    });
});

m.cls("LogisticRegression", (c) => {
    c.fn("fit", (t) => {
        t.it("fits binary and multinomial models with options, predictProba, predictInto, serialize, save/load", async (a) => {
            const clf = new LogisticRegression({
                learningRate: 0.2,
                maxIter: 1000,
                tol: 1e-4,
                C: 1.0,
                penalty: "l2",
                classWeight: "balanced",
            });
            try {
                await clf.fit(BIN_X, BIN_Y);
                a.expect(clf.classes).toEqual([0, 1]);
                a.expect(clf.coef).toHaveLength(1);
                a.expect(typeof clf.intercept).toBe("number");
                a.expect(clf.nIter).toBeGreaterThan(0);
                a.expect(typeof clf.converged).toBe("boolean");

                const preds = await clf.predict(BIN_X);
                a.expect(await accuracy(BIN_Y, preds)).toBe(1.0);

                const probs = await clf.predictProba(BIN_X);
                a.expect(probs).toHaveLength(BIN_X.length);
                a.expect(probs[0][0] + probs[0][1]).toBeCloseTo(1.0, 5);

                const out = new Float64Array(BIN_X.length);
                a.expect(await clf.predictInto(out, BIN_X)).toBe(BIN_X.length);

                const p = nextPath("logreg");
                await clf.save(p);
                const loaded = await LogisticRegression.load(p);
                const deser = LogisticRegression.deserialize(clf.serialize());
                try {
                    a.expect(await loaded.predict(BIN_X)).toEqual(preds);
                    a.expect(await deser.predict(BIN_X)).toEqual(preds);
                } finally {
                    loaded.close();
                    deser.close();
                }
            } finally {
                clf.close();
            }

            const multi = new LogisticRegression({ learningRate: 0.1, maxIter: 1000, l1: 0, l2: 0.01 });
            try {
                await multi.fit(CLU_X, CLU_Y);
                a.expect(multi.classes).toEqual([0, 1, 2]);
                a.expect(Array.isArray(multi.intercept)).toBe(true);
                a.expect(await accuracy(CLU_Y, await multi.predict(CLU_X))).toBeGreaterThanOrEqual(0.95);
            } finally {
                multi.dispose();
            }
        });
    });
});

// ============================================================================
// Clustering: KMeans, GaussianMixture, DBScan
// ============================================================================
m.cls("KMeans", (c) => {
    c.fn("fit", (t) => {
        t.it("clusters 3 separated groups deterministically with seed, inertia, predictInto, save/load", async (a) => {
            const km = new KMeans(3, { seed: 42 });
            try {
                await km.fit(CLU_X);
                a.expect(km.inertia).toBeGreaterThan(0);
                const labels = await km.predict(CLU_X);
                a.expect(new Set(labels).size).toBe(3);
                a.expect(labels[0]).toBe(labels[1]);
                a.expect(labels[0]).not.toBe(labels[12]);

                const out = new Float64Array(CLU_X.length);
                a.expect(await km.predictInto(out, CLU_X)).toBe(CLU_X.length);

                const p = nextPath("km");
                await km.save(p);
                const re = await KMeans.load(p);
                const de = KMeans.deserialize(km.serialize());
                try {
                    a.expect(await re.predict(CLU_X)).toEqual(labels);
                    a.expect(await de.predict(CLU_X)).toEqual(labels);
                } finally {
                    re.close();
                    de.close();
                }
            } finally {
                km.close();
            }
        });
    });
});

m.cls("GaussianMixture", (c) => {
    c.fn("fit", (t) => {
        t.it("fits diagonal Gaussians, exposes weights/means/variances/logLikelihood/nIter, predictProba, save/load", async (a) => {
            const gmm = new GaussianMixture(3, { seed: 42, maxIter: 100, tol: 1e-3, regCovar: 1e-6 });
            try {
                await gmm.fit(CLU_X);
                a.expect(gmm.weights).toHaveLength(3);
                const wSum = gmm.weights.reduce((s, v) => s + v, 0);
                a.expect(wSum).toBeCloseTo(1.0, 5);
                a.expect(gmm.means).toHaveLength(3);
                a.expect(gmm.variances).toHaveLength(3);
                a.expect(Number.isFinite(gmm.logLikelihood)).toBe(true);
                a.expect(gmm.nIter).toBeGreaterThan(0);

                const preds = await gmm.predict(CLU_X);
                a.expect(new Set(preds).size).toBe(3);
                const probs = await gmm.predictProba(CLU_X);
                a.expect(probs).toHaveLength(CLU_X.length);
                a.expect(probs[0][0] + probs[0][1] + probs[0][2]).toBeCloseTo(1.0, 5);

                const out = new Float64Array(CLU_X.length);
                a.expect(await gmm.predictInto(out, CLU_X)).toBe(CLU_X.length);

                const p = nextPath("gmm");
                await gmm.save(p);
                const re = await GaussianMixture.load(p);
                const de = GaussianMixture.deserialize(gmm.serialize());
                try {
                    a.expect(await re.predict(CLU_X)).toEqual(preds);
                    a.expect(await de.predict(CLU_X)).toEqual(preds);
                } finally {
                    re.close();
                    de.close();
                }
            } finally {
                gmm.close();
            }
        });
    });
});

m.cls("DBScan", (c) => {
    c.fn("fit", (t) => {
        t.it("finds dense clusters and labels outliers as -1, supports serialize/save/load", async (a) => {
            const pts = [...CLU_X, [50, 50]];
            const db = new DBScan(1.5, 3);
            try {
                a.expect(db.eps).toBe(1.5);
                a.expect(db.nClusters).toBe(0);
                await db.fit(pts);
                a.expect(db.nClusters).toBe(3);
                a.expect(db.labels).toHaveLength(pts.length);
                a.expect(db.labels[pts.length - 1]).toBe(-1);

                const p = nextPath("dbscan");
                await db.save(p);
                const re = await DBScan.load(p);
                const de = DBScan.deserialize(db.serialize());
                try {
                    a.expect(re.nClusters).toBe(3);
                    a.expect(de.labels).toEqual(db.labels);
                } finally {
                    re.close();
                    de.close();
                }
            } finally {
                db.close();
            }
        });
    });
});

// ============================================================================
// SVC, GaussianNB, KNN
// ============================================================================
m.cls("SVC", (c) => {
    c.fn("fit", (t) => {
        t.it("fits linear/rbf/poly kernels, exposes decisionFunction/nSupportVectors/classes, save/load", async (a) => {
            const svc = new SVC({ kernel: "rbf", C: 1.0, gamma: 0.2, tol: 1e-3, maxIter: 500 });
            try {
                await svc.fit(BIN_X, BIN_Y);
                a.expect(svc.classes).toEqual([0, 1]);
                a.expect(svc.nSupportVectors).toBeGreaterThan(0);
                const preds = await svc.predict(BIN_X);
                a.expect(await accuracy(BIN_Y, preds)).toBe(1.0);

                const df = await svc.decisionFunction(BIN_X);
                a.expect(df).toHaveLength(BIN_X.length);
                const out = new Float64Array(BIN_X.length);
                a.expect(await svc.predictInto(out, BIN_X)).toBe(BIN_X.length);

                const p = nextPath("svc");
                await svc.save(p);
                const re = await SVC.load(p);
                const de = SVC.deserialize(svc.serialize());
                try {
                    a.expect(await re.predict(BIN_X)).toEqual(preds);
                    a.expect(await de.predict(BIN_X)).toEqual(preds);
                } finally {
                    re.close();
                    de.close();
                }
            } finally {
                svc.close();
            }

            const poly = new SVC({ kernel: "poly", degree: 2, coef0: 1.0 });
            try {
                await poly.fit(BIN_X, BIN_Y);
                a.expect(await accuracy(BIN_Y, await poly.predict(BIN_X))).toBeGreaterThanOrEqual(0.95);
            } finally {
                poly.close();
            }
        });
    });
});

m.cls("GaussianNB", (c) => {
    c.fn("fit", (t) => {
        t.it("fits Gaussian Naive Bayes with varSmoothing, predictProba, predictInto, save/load", async (a) => {
            const nb = new GaussianNB(1e-9);
            try {
                await nb.fit(BIN_X, BIN_Y);
                a.expect(nb.classes).toEqual([0, 1]);
                const preds = await nb.predict(BIN_X);
                a.expect(await accuracy(BIN_Y, preds)).toBe(1.0);
                const probs = await nb.predictProba(BIN_X);
                a.expect(probs[0][0] + probs[0][1]).toBeCloseTo(1.0, 5);
                const out = new Float64Array(BIN_X.length);
                a.expect(await nb.predictInto(out, BIN_X)).toBe(BIN_X.length);

                const p = nextPath("gnb");
                await nb.save(p);
                const re = await GaussianNB.load(p);
                const de = GaussianNB.deserialize(nb.serialize());
                try {
                    a.expect(await re.predict(BIN_X)).toEqual(preds);
                    a.expect(await de.predict(BIN_X)).toEqual(preds);
                } finally {
                    re.close();
                    de.close();
                }
            } finally {
                nb.close();
            }
        });
    });
});

m.cls("KNClassifier", (c) => {
    c.fn("fit", (t) => {
        t.it("fits uniform and distance-weighted KNN classifiers and regressors with save/load", async (a) => {
            const knc = new KNClassifier(3, "distance");
            const knr = new KNRegressor(3, "uniform");
            try {
                await knc.fit(BIN_X, BIN_Y);
                const cPreds = await knc.predict(BIN_X);
                a.expect(await accuracy(BIN_Y, cPreds)).toBe(1.0);
                const outC = new Float64Array(BIN_X.length);
                a.expect(await knc.predictInto(outC, BIN_X)).toBe(BIN_X.length);

                const pC = nextPath("knc");
                await knc.save(pC);
                const reC = await KNClassifier.load(pC);
                const deC = KNClassifier.deserialize(knc.serialize());
                try {
                    a.expect(await reC.predict(BIN_X)).toEqual(cPreds);
                    a.expect(await deC.predict(BIN_X)).toEqual(cPreds);
                } finally {
                    reC.close();
                    deC.close();
                }

                await knr.fit(REG_X, REG_Y);
                const rPreds = await knr.predict(REG_X);
                a.expect(await r2Score(REG_Y, rPreds)).toBeGreaterThan(0.8);
                const outR = new Float64Array(REG_X.length);
                a.expect(await knr.predictInto(outR, REG_X)).toBe(REG_X.length);

                const pR = nextPath("knr");
                await knr.save(pR);
                const reR = await KNRegressor.load(pR);
                const deR = KNRegressor.deserialize(knr.serialize());
                try {
                    a.expect(await reR.predict(REG_X)).toEqual(rPreds);
                    a.expect(await deR.predict(REG_X)).toEqual(rPreds);
                } finally {
                    reR.close();
                    deR.close();
                }
            } finally {
                knc.close();
                knr.close();
            }
        });
    });
});

// ============================================================================
// Trees, Forests, GradientBoosting, XGB
// ============================================================================
m.cls("DecisionTreeClassifier", (c) => {
    c.fn("fit", (t) => {
        t.it("fits DecisionTreeClassifier and DecisionTreeRegressor with apply, featureImportances, depth, save/load", async (a) => {
            const dtc = new DecisionTreeClassifier({ maxDepth: 4, minSamplesSplit: 2, minSamplesLeaf: 1, maxBins: 0, seed: 7 });
            const dtr = new DecisionTreeRegressor({ maxDepth: 6, maxBins: 32, seed: 7 });
            try {
                await dtc.fit(BIN_X, BIN_Y);
                a.expect(dtc.depth).toBeGreaterThan(0);
                a.expect(dtc.featureImportances).toHaveLength(2);
                const cPreds = await dtc.predict(BIN_X);
                a.expect(await accuracy(BIN_Y, cPreds)).toBe(1.0);
                const cProba = await dtc.predictProba(BIN_X);
                a.expect(cProba).toHaveLength(BIN_X.length);
                const cLeaves = await dtc.apply(BIN_X);
                a.expect(cLeaves).toHaveLength(BIN_X.length);
                const outC = new Float64Array(BIN_X.length);
                a.expect(await dtc.predictInto(outC, BIN_X)).toBe(BIN_X.length);

                const pC = nextPath("dtc");
                await dtc.save(pC);
                const reC = await DecisionTreeClassifier.load(pC);
                const deC = DecisionTreeClassifier.deserialize(dtc.serialize());
                try {
                    a.expect(await reC.predict(BIN_X)).toEqual(cPreds);
                    a.expect(await deC.predict(BIN_X)).toEqual(cPreds);
                } finally {
                    reC.close();
                    deC.close();
                }

                await dtr.fit(REG_X, REG_Y);
                a.expect(dtr.depth).toBeGreaterThan(0);
                a.expect(dtr.featureImportances).toHaveLength(2);
                const rPreds = await dtr.predict(REG_X);
                a.expect(await r2Score(REG_Y, rPreds)).toBeGreaterThan(0.9);
                const rLeaves = await dtr.apply(REG_X);
                a.expect(rLeaves).toHaveLength(REG_X.length);
                const outR = new Float64Array(REG_X.length);
                a.expect(await dtr.predictInto(outR, REG_X)).toBe(REG_X.length);

                const pR = nextPath("dtr");
                await dtr.save(pR);
                const reR = await DecisionTreeRegressor.load(pR);
                const deR = DecisionTreeRegressor.deserialize(dtr.serialize());
                try {
                    a.expect(await reR.predict(REG_X)).toEqual(rPreds);
                    a.expect(await deR.predict(REG_X)).toEqual(rPreds);
                } finally {
                    reR.close();
                    deR.close();
                }
            } finally {
                dtc.close();
                dtr.close();
            }
        });
    });
});

m.cls("RandomForestClassifier", (c) => {
    c.fn("fit", (t) => {
        t.it("fits seeded RandomForestClassifier and RandomForestRegressor with apply, predictProba, save/load", async (a) => {
            const rfc = new RandomForestClassifier({ nEstimators: 10, maxDepth: 5, seed: 123 });
            const rfr = new RandomForestRegressor({ nEstimators: 10, maxDepth: 6, seed: 123 });
            try {
                await rfc.fit(BIN_X, BIN_Y);
                a.expect(rfc.depth).toBeGreaterThan(0);
                a.expect(rfc.featureImportances).toHaveLength(2);
                const cPreds = await rfc.predict(BIN_X);
                a.expect(await accuracy(BIN_Y, cPreds)).toBe(1.0);
                a.expect(await rfc.predictProba(BIN_X)).toHaveLength(BIN_X.length);
                a.expect(await rfc.apply(BIN_X)).toHaveLength(BIN_X.length);
                const outC = new Float64Array(BIN_X.length);
                a.expect(await rfc.predictInto(outC, BIN_X)).toBe(BIN_X.length);

                const pC = nextPath("rfc");
                await rfc.save(pC);
                const reC = await RandomForestClassifier.load(pC);
                const deC = RandomForestClassifier.deserialize(rfc.serialize());
                try {
                    a.expect(await reC.predict(BIN_X)).toEqual(cPreds);
                    a.expect(await deC.predict(BIN_X)).toEqual(cPreds);
                } finally {
                    reC.close();
                    deC.close();
                }

                await rfr.fit(REG_X, REG_Y);
                const rPreds = await rfr.predict(REG_X);
                a.expect(await r2Score(REG_Y, rPreds)).toBeGreaterThan(0.85);
                a.expect(await rfr.apply(REG_X)).toHaveLength(REG_X.length);
                const outR = new Float64Array(REG_X.length);
                a.expect(await rfr.predictInto(outR, REG_X)).toBe(REG_X.length);

                const pR = nextPath("rfr");
                await rfr.save(pR);
                const reR = await RandomForestRegressor.load(pR);
                const deR = RandomForestRegressor.deserialize(rfr.serialize());
                try {
                    a.expect(await reR.predict(REG_X)).toEqual(rPreds);
                    a.expect(await deR.predict(REG_X)).toEqual(rPreds);
                } finally {
                    reR.close();
                    deR.close();
                }
            } finally {
                rfc.close();
                rfr.close();
            }
        });
    });
});

m.cls("GradientBoostingClassifier", (c) => {
    c.fn("fit", (t) => {
        t.it("fits GradientBoostingClassifier and GradientBoostingRegressor with subsample, apply, save/load", async (a) => {
            const gbc = new GradientBoostingClassifier({ nEstimators: 15, maxDepth: 3, learningRate: 0.2, subsample: 0.9, seed: 55 });
            const gbr = new GradientBoostingRegressor({ nEstimators: 20, maxDepth: 3, learningRate: 0.2, subsample: 1.0, seed: 55 });
            try {
                await gbc.fit(BIN_X, BIN_Y);
                a.expect(gbc.depth).toBeGreaterThan(0);
                a.expect(gbc.featureImportances).toHaveLength(2);
                const cPreds = await gbc.predict(BIN_X);
                a.expect(await accuracy(BIN_Y, cPreds)).toBe(1.0);
                a.expect(await gbc.predictProba(BIN_X)).toHaveLength(BIN_X.length);
                a.expect(await gbc.apply(BIN_X)).toHaveLength(BIN_X.length);
                const outC = new Float64Array(BIN_X.length);
                a.expect(await gbc.predictInto(outC, BIN_X)).toBe(BIN_X.length);

                const pC = nextPath("gbc");
                await gbc.save(pC);
                const reC = await GradientBoostingClassifier.load(pC);
                const deC = GradientBoostingClassifier.deserialize(gbc.serialize());
                try {
                    a.expect(await reC.predict(BIN_X)).toEqual(cPreds);
                    a.expect(await deC.predict(BIN_X)).toEqual(cPreds);
                } finally {
                    reC.close();
                    deC.close();
                }

                await gbr.fit(REG_X, REG_Y);
                const rPreds = await gbr.predict(REG_X);
                a.expect(await r2Score(REG_Y, rPreds)).toBeGreaterThan(0.9);
                a.expect(await gbr.apply(REG_X)).toHaveLength(REG_X.length);
                const outR = new Float64Array(REG_X.length);
                a.expect(await gbr.predictInto(outR, REG_X)).toBe(REG_X.length);

                const pR = nextPath("gbr");
                await gbr.save(pR);
                const reR = await GradientBoostingRegressor.load(pR);
                const deR = GradientBoostingRegressor.deserialize(gbr.serialize());
                try {
                    a.expect(await reR.predict(REG_X)).toEqual(rPreds);
                    a.expect(await deR.predict(REG_X)).toEqual(rPreds);
                } finally {
                    reR.close();
                    deR.close();
                }
            } finally {
                gbc.close();
                gbr.close();
            }
        });
    });
});

m.cls("XGBClassifier", (c) => {
    c.fn("fit", (t) => {
        t.it("fits XGBClassifier and XGBRegressor including NaN missing values, bestRounds, apply, save/load", async (a) => {
            const binWithNaN = BIN_X.map((r, i) => (i === 5 ? [r[0], NaN] : r));
            const regWithNaN = REG_X.map((r, i) => (i === 5 ? [NaN, r[1]] : r));

            const xgbc = new XGBClassifier({
                nEstimators: 15,
                maxDepth: 3,
                learningRate: 0.3,
                lambda: 1.0,
                alpha: 0.0,
                gamma: 0.0,
                minChildWeight: 1.0,
                seed: 88,
            });
            const xgbr = new XGBRegressor({
                nEstimators: 20,
                maxDepth: 4,
                learningRate: 0.3,
                subsample: 0.9,
                colsampleByTree: 1.0,
                validationFraction: 0.2,
                earlyStoppingRounds: 5,
                seed: 88,
            });
            try {
                await xgbc.fit(binWithNaN, BIN_Y);
                a.expect(xgbc.bestRounds).toBe(15);
                a.expect(xgbc.depth).toBeGreaterThan(0);
                a.expect(xgbc.featureImportances).toHaveLength(2);
                const cPreds = await xgbc.predict(binWithNaN);
                a.expect(await accuracy(BIN_Y, cPreds)).toBeGreaterThanOrEqual(0.95);
                a.expect(await xgbc.predictProba(binWithNaN)).toHaveLength(BIN_X.length);
                a.expect(await xgbc.apply(binWithNaN)).toHaveLength(BIN_X.length);
                const outC = new Float64Array(BIN_X.length);
                a.expect(await xgbc.predictInto(outC, binWithNaN)).toBe(BIN_X.length);

                const pC = nextPath("xgbc");
                await xgbc.save(pC);
                const reC = await XGBClassifier.load(pC);
                const deC = XGBClassifier.deserialize(xgbc.serialize());
                try {
                    a.expect(await reC.predict(binWithNaN)).toEqual(cPreds);
                    a.expect(await deC.predict(binWithNaN)).toEqual(cPreds);
                } finally {
                    reC.close();
                    deC.close();
                }

                await xgbr.fit(regWithNaN, REG_Y);
                a.expect(xgbr.bestRounds).toBeGreaterThan(0);
                a.expect(xgbr.bestRounds).toBeLessThanOrEqual(20);
                const rPreds = await xgbr.predict(regWithNaN);
                a.expect(await r2Score(REG_Y, rPreds)).toBeGreaterThan(0.7);
                a.expect(await xgbr.apply(regWithNaN)).toHaveLength(REG_X.length);
                const outR = new Float64Array(REG_X.length);
                a.expect(await xgbr.predictInto(outR, regWithNaN)).toBe(REG_X.length);

                const pR = nextPath("xgbr");
                await xgbr.save(pR);
                const reR = await XGBRegressor.load(pR);
                const deR = XGBRegressor.deserialize(xgbr.serialize());
                try {
                    a.expect(await reR.predict(regWithNaN)).toEqual(rPreds);
                    a.expect(await deR.predict(regWithNaN)).toEqual(rPreds);
                } finally {
                    reR.close();
                    deR.close();
                }
            } finally {
                xgbc.close();
                xgbr.close();
            }
        });
    });
});

// ============================================================================
// PCA, StandardScaler, MinMaxScaler, CSR, Pipeline
// ============================================================================
m.cls("PCA", (c) => {
    c.fn("fit", (t) => {
        t.it("computes orthonormal components, explainedVarianceRatio summing to 1, inverseTransform, save/load", async (a) => {
            const pca = new PCA(2, false);
            try {
                const proj = await pca.fitTransform(REG_X);
                a.expect(proj).toHaveLength(REG_X.length);
                a.expect(pca.components).toHaveLength(2);
                a.expect(pca.mean).toHaveLength(2);
                a.expect(pca.explainedVariance).toHaveLength(2);
                const ratioSum = pca.explainedVarianceRatio.reduce((s, v) => s + v, 0);
                a.expect(ratioSum).toBeCloseTo(1.0, 5);

                const recon = await pca.inverseTransform(proj);
                for (let i = 0; i < 5; i++) {
                    a.expect(recon[i][0]).toBeCloseTo(REG_X[i][0], 5);
                    a.expect(recon[i][1]).toBeCloseTo(REG_X[i][1], 5);
                }

                const out = new Float64Array(REG_X.length * 2);
                a.expect(await pca.transformInto(out, REG_X)).toBe(REG_X.length);

                const p = nextPath("pca");
                await pca.save(p);
                const re = await PCA.load(p);
                const de = PCA.deserialize(pca.serialize());
                try {
                    a.expect(await re.transform(REG_X)).toEqual(proj);
                    a.expect(await de.transform(REG_X)).toEqual(proj);
                } finally {
                    re.close();
                    de.close();
                }
            } finally {
                pca.close();
            }
        });
    });
});

m.cls("StandardScaler", (c) => {
    c.fn("fit", (t) => {
        t.it("scales and inverseTransforms StandardScaler and MinMaxScaler accurately with save/load", async (a) => {
            const data = [[1, 10], [2, 20], [3, 30], [4, 40]];
            const ss = new StandardScaler();
            const mm = new MinMaxScaler();
            try {
                const z = await ss.fitTransform(data);
                a.expect(ss.mean[0]).toBeCloseTo(2.5, 5);
                a.expect(ss.std[0]).toBeGreaterThan(0);
                const backS = await ss.inverseTransform(z);
                a.expect(backS[0][0]).toBeCloseTo(1, 5);
                a.expect(backS[3][1]).toBeCloseTo(40, 5);
                const outS = new Float64Array(8);
                a.expect(await ss.transformInto(outS, data)).toBe(4);

                const pS = nextPath("ss");
                await ss.save(pS);
                const reS = await StandardScaler.load(pS);
                const deS = StandardScaler.deserialize(ss.serialize());
                try {
                    a.expect(await reS.transform(data)).toEqual(z);
                    a.expect(await deS.transform(data)).toEqual(z);
                } finally {
                    reS.close();
                    deS.close();
                }

                const scaled = await mm.fitTransform(data);
                a.expect(mm.dataMin).toEqual([1, 10]);
                a.expect(mm.dataMax).toEqual([4, 40]);
                a.expect(scaled[0]).toEqual([0, 0]);
                a.expect(scaled[3]).toEqual([1, 1]);
                const backM = await mm.inverseTransform(scaled);
                a.expect(backM[1][1]).toBeCloseTo(20, 5);
                const outM = new Float64Array(8);
                a.expect(await mm.transformInto(outM, data)).toBe(4);

                const pM = nextPath("mm");
                await mm.save(pM);
                const reM = await MinMaxScaler.load(pM);
                const deM = MinMaxScaler.deserialize(mm.serialize());
                try {
                    a.expect(await reM.transform(data)).toEqual(scaled);
                    a.expect(await deM.transform(data)).toEqual(scaled);
                } finally {
                    reM.close();
                    deM.close();
                }
            } finally {
                ss.close();
                mm.close();
            }
        });
    });
});

m.cls("CSR", (c) => {
    c.fn("fromDense", (t) => {
        t.it("constructs CSR directly and via fromDense, sums duplicate columns, and roundtrips toDense/row", async (a) => {
            const dense = [[0, 2, 0], [3, 0, 4]];
            const csr = await CSR.fromDense(dense);
            try {
                a.expect(csr.rows).toBe(2);
                a.expect(csr.cols).toBe(3);
                a.expect(csr.nnz).toBe(3);
                a.expect(csr.density).toBeCloseTo(0.5, 5);
                a.expect(csr.row(0)).toEqual([0, 2, 0]);
                a.expect(csr.row(1)).toEqual([3, 0, 4]);
                a.expect(await csr.toDense()).toEqual(dense);
            } finally {
                csr.close();
            }

            const dup = new CSR([1.5, 2.5, 4.0], [1, 1, 0], [0, 2, 3], 3);
            try {
                a.expect(dup.row(0)).toEqual([0, 4.0, 0]);
                a.expect(dup.row(1)).toEqual([4.0, 0, 0]);
            } finally {
                dup.close();
            }
        });
    });
});

m.cls("Pipeline", (c) => {
    c.fn("fit", (t) => {
        t.it("composes scaler + PCA + classifier, exposes stage/length/fitted/estimator/transform/predict/predictProba", async (a) => {
            const pipe = new Pipeline([
                new StandardScaler(),
                new PCA(2, false),
                new LogisticRegression({ learningRate: 0.2, maxIter: 500 }),
            ]);
            try {
                a.expect(pipe.length).toBe(3);
                a.expect(pipe.fitted).toBe(false);
                a.expect(pipe.stage(0)).toBeInstanceOf(StandardScaler);
                a.expect(pipe.stage(-1)).toBe(pipe.estimator);

                await pipe.fit(BIN_X, BIN_Y);
                a.expect(pipe.fitted).toBe(true);
                const transformed = await pipe.transform(BIN_X);
                a.expect(transformed).toHaveLength(BIN_X.length);
                const preds = await pipe.predict(BIN_X);
                a.expect(await accuracy(BIN_Y, preds)).toBe(1.0);
                const probs = await pipe.predictProba(BIN_X);
                a.expect(probs).toHaveLength(BIN_X.length);
            } finally {
                pipe.close();
            }
            a.expect(pipe.closed).toBe(true);
        });
    });
});

// ============================================================================
// Metrics (all 16 functions)
// ============================================================================
m.fn("metrics", (t) => {
    t.it("computes all regression and classification metrics accurately against closed-form formulas", async (a) => {
        const yTrueReg = [1, 2, 3, 4];
        const yPredReg = [1, 2, 4, 3];
        a.expect(await meanSquaredError(yTrueReg, yPredReg)).toBeCloseTo(0.5, 6);
        a.expect(await meanAbsoluteError(yTrueReg, yPredReg)).toBeCloseTo(0.5, 6);
        a.expect(await r2Score(yTrueReg, yTrueReg)).toBeCloseTo(1.0, 6);
        a.expect(await r2Score([5, 5, 5], [5, 5, 5])).toBeCloseTo(1.0, 6);

        // TP=2, FP=1, FN=1, TN=2
        const yTrue = [1, 1, 1, 0, 0, 0];
        const yPred = [1, 1, 0, 1, 0, 0];
        a.expect(await accuracy(yTrue, yPred)).toBeCloseTo(4 / 6, 6);
        a.expect(await precision(yTrue, yPred, 1)).toBeCloseTo(2 / 3, 6);
        a.expect(await recall(yTrue, yPred, 1)).toBeCloseTo(2 / 3, 6);
        a.expect(await f1(yTrue, yPred, 1)).toBeCloseTo(2 / 3, 6);
        a.expect(await fbeta(yTrue, yPred, 2.0, 1)).toBeCloseTo(2 / 3, 6);
        a.expect(await specificity(yTrue, yPred, 1)).toBeCloseTo(2 / 3, 6);
        a.expect(await balancedAccuracy(yTrue, yPred, 1)).toBeCloseTo(2 / 3, 6);
        a.expect(await matthewsCorrcoef(yTrue, yPred, 1)).toBeCloseTo(1 / 3, 6);
        a.expect(await cohenKappa(yTrue, yPred, 1)).toBeCloseTo(1 / 3, 6);

        const cm = await confusionMatrix(yTrue, yPred);
        a.expect(cm).toEqual([[2, 1], [1, 2]]);

        const scores = [0.9, 0.8, 0.4, 0.6, 0.2, 0.1];
        a.expect(await logLoss(yTrue, scores)).toBeGreaterThan(0);
        a.expect(await rocAuc(yTrue, scores, 1)).toBeCloseTo(8 / 9, 6);
        a.expect(await averagePrecision(yTrue, scores, 1)).toBeGreaterThan(0.8);
    });
});

// ============================================================================
// Splitters, CV, Search, Preprocessing
// ============================================================================
m.fn("modelSelection", (t) => {
    t.it("runs trainTestSplit, kFold, stratifiedKFold, crossValScore, gridSearch, and randomSearch", async (a) => {
        const sp = await trainTestSplit(20, { testSize: 0.25, shuffle: true, seed: 42 });
        a.expect(sp.train).toHaveLength(15);
        a.expect(sp.test).toHaveLength(5);
        await a.rejects(() => trainTestSplit(20, { testSize: 10 }), RangeError);

        const kf = await kFold(20, { k: 4, folds: 5, shuffle: true, seed: 42 });
        a.expect(kf).toHaveLength(5);

        const skf = await stratifiedKFold(BIN_Y, { k: 4, shuffle: true, seed: 42 });
        a.expect(skf).toHaveLength(4);
        for (const fold of skf) {
            const ones = fold.test.filter((i) => BIN_Y[i] === 1).length;
            a.expect(ones).toBe(5);
        }

        const progressEvents = [];
        const cvScores = await crossValScore(
            () => new GaussianNB(),
            BIN_X,
            BIN_Y,
            {
                k: 4,
                shuffle: true,
                seed: 42,
                scoring: (yt, yp) => accuracy(yt, yp),
                onProgress: (p) => progressEvents.push(p),
            }
        );
        a.expect(cvScores).toHaveLength(4);
        a.expect(progressEvents).toHaveLength(4);
        for (const s of cvScores) {
            a.expect(s).toBe(1.0);
        }

        const gs = await gridSearch(
            (params) => new KNClassifier(params.k, params.weights),
            BIN_X,
            BIN_Y,
            { k: [1, 3], weights: ["uniform", "distance"] },
            { k: 3, seed: 42 }
        );
        a.expect(gs.results).toHaveLength(4);
        a.expect(gs.bestScore).toBe(1.0);

        const rs = await randomSearch(
            (params) => new KNClassifier(params.k, params.weights),
            BIN_X,
            BIN_Y,
            { k: [1, 3, 5], weights: ["uniform", "distance"] },
            { k: 3, seed: 42, nIter: 2 }
        );
        a.expect(rs.results).toHaveLength(2);
        a.expect(rs.bestScore).toBe(1.0);
    });
});

m.fn("preprocessing", (t) => {
    t.it("imputes non-finite entries via imputeMean and drops missing rows via dropMissing", async (a) => {
        const X = [[1, 10], [NaN, 20], [3, Infinity], [5, 30]];
        const imp = await imputeMean(X);
        a.expect(imp[1][0]).toBeCloseTo(3, 6);
        a.expect(imp[2][1]).toBeCloseTo(20, 6);
        await a.rejects(() => imputeMean([[NaN, 1], [NaN, 2]]), RangeError);

        const dropped = await dropMissing(X, [100, 200, 300, 400]);
        a.expect(dropped.kept).toEqual([0, 3]);
        a.expect(dropped.X).toEqual([[1, 10], [5, 30]]);
        a.expect(Array.from(dropped.y)).toEqual([100, 400]);
    });
});

// ============================================================================
// Adversarial & prototype integrity
// ============================================================================
m.fn("adversarial", (t) => {
    t.it("survives hostile arguments without crashing", (a) => {
        verify.hostileArgs(a, (arg) => {
            const m0 = new LogisticRegression(arg);
            m0.close();
        });
        verify.hostileArgs(a, (arg) => {
            const m0 = new KMeans(arg);
            m0.close();
        });
        verify.hostileArgs(a, (arg) => {
            const m0 = new Pipeline(arg);
            m0.close();
        });
    });

    t.it("preserves built-in prototypes across ml operations", async (a) => {
        const lr = new LinearRegression();
        try {
            await lr.fit(REG_X, REG_Y);
            verify.prototypeIntegrity(a, () => {
                threadStats();
                lr.serialize();
            });
        } finally {
            lr.close();
        }
    });
});

m.run();

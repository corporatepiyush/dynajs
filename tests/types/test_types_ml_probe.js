// covers: contract dyna:ml.*
// Each check pairs with a line of tests/types/ml/ml_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_ml_probe");
import * as ml from "dyna:ml";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
const grid = { a: [1, 2], b: ["x"] };
// ml
const lr = new ml.LinearRegression(); await lr.fit(X, y); const blob = lr.serialize();
await throws("deserialize DataView", () => ml.LinearRegression.deserialize(new DataView(blob.buffer.slice(blob.byteOffset, blob.byteOffset + blob.length))), TypeError);
await throws("deserialize string", () => ml.LinearRegression.deserialize("abc"), TypeError);
await throws("deserialize number[]", () => ml.LinearRegression.deserialize([1, 2]), TypeError);
await throws("deserialize null", () => ml.LinearRegression.deserialize(null), TypeError);
ok(ml.LinearRegression.deserialize(blob) instanceof ml.LinearRegression, "deserialize Uint8Array");
ok(ml.LinearRegression.deserialize(blob.buffer.slice(blob.byteOffset, blob.byteOffset + blob.length)) instanceof ml.LinearRegression, "deserialize ArrayBuffer");
const r = await ml.gridSearch((p) => { ok(typeof p.a === "number" && p.b === "x", "grid point shape"); return new ml.LinearRegression(); }, X, y, grid, { k: 2 });
ok([1, 2].includes(r.best.a) && r.best.b === "x" && Array.isArray(r.results) && r.results.length === 2 && typeof r.bestScore === "number", "SearchResult shape");
ok(r.results.every((e) => [1, 2].includes(e.params.a) && Array.isArray(e.scores) && typeof e.mean === "number"), "result entry shape");
const rr = await ml.randomSearch(() => new ml.LinearRegression(), X, y, { a: [1, 2] }, { nIter: 2, k: 2 }); ok(rr.results.length === 2, "randomSearch nIter 2");
await throws("grid empty list", () => ml.gridSearch(() => new ml.LinearRegression(), X, y, { a: [] }, { k: 2 }), TypeError);
await throws("grid non-array", () => ml.gridSearch(() => new ml.LinearRegression(), X, y, { a: 1 }, { k: 2 }), TypeError);
await throws("grid empty", () => ml.gridSearch(() => new ml.LinearRegression(), X, y, {}, { k: 2 }), TypeError);
await throws("factory undefined", () => ml.gridSearch(() => undefined, X, y, { a: [1] }, { k: 2 }), TypeError);
await throws("factory no fit", () => ml.crossValScore(() => ({ predict() { return [0]; } }), X, y, { k: 2 }), TypeError);
await throws("factory no predict", () => ml.crossValScore(() => ({ fit() {} }), X, y, { k: 2 }), TypeError);
await throws("predict Float64Array", () => ml.crossValScore(() => ({ fit() {}, predict(a) { return new Float64Array(a.length); } }), X, y, { k: 2 }), TypeError);
await throws("gridSearch unknown key zz", () => ml.gridSearch(() => new ml.LinearRegression(), X, y, { a: [1] }, { k: 2, zz: 1 }), TypeError);
await throws("crossValScore unknown key", () => ml.crossValScore(() => new ml.LinearRegression(), X, y, { k: 2, zz: 1 }), TypeError);
ok((await ml.crossValScore(() => new ml.LinearRegression(), X, y, { folds: 3, shuffle: true, seed: 1 })).length === 3, "folds+shuffle");
await throws("k 1", () => ml.crossValScore(() => new ml.LinearRegression(), X, y, { k: 1 }), RangeError);
let closes = 0; await ml.crossValScore(() => ({ fit() {}, predict(a) { return a.map(() => 0); }, close() { closes++; } }), X, y, { k: 2 }); ok(closes === 2, "close called per fold " + closes);
ok((await ml.crossValScore(() => ({ fit() {}, predict(a) { return a.map(() => 0); } }), X, y, { k: 2 })).length === 2, "no close ok");
ok((await ml.crossValScore(() => new ml.LinearRegression(), X, y, { k: 2 })).length === 2, "class estimator ok");
ok((await ml.crossValScore(() => new ml.LinearRegression(), X, y, { k: 2, scoring: async () => 1 })).length === 2, "async scoring ok");
// serialize
{
    const Xp = [[1, 0], [2, 1], [3, 0], [4, 1], [5, 0], [6, 1], [7, 0], [8, 1]], yc = [0, 1, 0, 1, 0, 1, 0, 1], yr = [1, 2, 3, 4, 5, 6, 7, 8];
    const regs = new Set(["LinearRegression", "DecisionTreeRegressor", "RandomForestRegressor", "GradientBoostingRegressor", "XGBRegressor", "KNRegressor"]);
    const names = ["LinearRegression", "LogisticRegression", "SVC", "GaussianNB", "DecisionTreeClassifier", "DecisionTreeRegressor", "RandomForestClassifier", "RandomForestRegressor", "GradientBoostingRegressor", "GradientBoostingClassifier", "XGBRegressor", "XGBClassifier", "KNClassifier", "KNRegressor"];
    let seen = 0;
    for (const n of names) {
        const m = new ml[n]();
        await m.fit(Xp, regs.has(n) ? yr : yc);
        const flat = new Float64Array(Xp.flat());
        const a = await m.predict(Xp), b = await m.predict(Xp, undefined, undefined, { as: "f64" }), c = await m.predict(Xp, undefined, undefined, { as: undefined }), d = await m.predict(flat, 8, 2, { as: "f64" }), e = await m.predict(flat, 8, 2);
        ok(Array.isArray(a) && b instanceof Float64Array && Array.isArray(c) && d instanceof Float64Array && Array.isArray(e) && a.length === 8 && b.length === 8, "ml predict shapes " + n);
        await throws("ml predict as f32 " + n, () => m.predict(Xp, undefined, undefined, { as: "f32" }), TypeError);
        m.close(); seen++;
    }
    for (const [n, mk] of [["KMeans", () => new ml.KMeans(2, 1)], ["GaussianMixture", () => new ml.GaussianMixture(2, { seed: 1 })]]) {
        const m = mk();
        await m.fit(Xp);
        const flat = new Float64Array(Xp.flat());
        const a = await m.predict(Xp), b = await m.predict(Xp, undefined, undefined, { as: "f64" }), c = await m.predict(flat, 8, 2, { as: undefined }), d = await m.predict(flat, 8, 2, { as: "f64" });
        ok(Array.isArray(a) && b instanceof Float64Array && Array.isArray(c) && d instanceof Float64Array && a.length === 8 && b.length === 8, "ml predict shapes " + n);
        await throws("ml predict as f32 " + n, () => m.predict(Xp, undefined, undefined, { as: "f32" }), TypeError);
        m.close(); seen++;
    }
    ok(seen === 16, "ml predict overloads probed on 16 classes");
}
print("test_types_ml_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();

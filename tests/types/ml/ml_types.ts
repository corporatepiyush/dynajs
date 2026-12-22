// tests/types/ml: compile-time contract of src/modules/ml/ml.d.ts search and serialize types (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError (runtime behaviour re-probed when authored; see REPORT types2).
import { crossValScore, gridSearch, randomSearch, LinearRegression, KMeans } from "dyna:ml";
import type { CVEstimator, CVOpts, GridPoint, SearchResult } from "dyna:ml";

type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

async function main() {
    const X = [[1], [2], [3]];
    const y = [1, 2, 3];

    const scores = await crossValScore(() => new LinearRegression(), X, y, { k: 2, seed: 1, shuffle: true, scoring: (t, p) => t.length - p.length, nJobs: 1, onProgress: ({ done, total }) => void (done / total) });
    assert<Eq<typeof scores, number[]>>();
    await crossValScore(() => new LinearRegression(), new Float64Array(6), new Float64Array(3), { folds: 3 });
    await crossValScore(() => new LinearRegression(), X, y, { k: 2, scoring: async () => 1 });
    await crossValScore(() => ({ fit() {}, predict: (m) => [0] }), X, y);
    await crossValScore(() => ({ async fit() {}, async predict(m) { return [0]; }, close() {} }), X, y);
    // @ts-expect-error an estimator needs fit() (TypeError)
    await crossValScore(() => ({ predict() { return [0]; } }), X, y);
    // @ts-expect-error an estimator needs predict() (TypeError)
    await crossValScore(() => ({ fit() {} }), X, y);
    // @ts-expect-error a factory returning nothing is a TypeError
    await crossValScore(() => undefined, X, y);
    // @ts-expect-error unknown option keys are TypeError
    await crossValScore(() => new LinearRegression(), X, y, { zz: 1 });

    const g = await gridSearch((p) => {
        assert<Eq<typeof p, { readonly a: 1 | 2; readonly b: "x" }>>();
        return new LinearRegression();
    }, X, y, { a: [1, 2], b: ["x"] }, { k: 2 });
    assert<Eq<typeof g.best, GridPoint<{ readonly a: readonly [1, 2]; readonly b: readonly ["x"] }>>>();
    assert<Eq<typeof g.best.a, 1 | 2>>();
    assert<Eq<(typeof g.results)[number]["params"]["b"], "x">>();
    assert<Eq<typeof g.bestScore, number>>();
    assert<Eq<(typeof g.results)[number]["scores"], number[]>>();
    const sr: SearchResult<{ n: readonly [number, ...number[]] }> = await gridSearch(() => new LinearRegression(), X, y, { n: [1, 2, 3] as [number, number, number] });
    void sr;
    // @ts-expect-error an empty candidate list is TypeError
    await gridSearch(() => new LinearRegression(), X, y, { a: [] });
    // @ts-expect-error a candidate list must be an array (TypeError)
    await gridSearch(() => new LinearRegression(), X, y, { a: 1 });
    // @ts-expect-error a factory returning nothing is a TypeError
    await gridSearch((p) => undefined, X, y, { a: [1] });

    const r = await randomSearch((p) => new LinearRegression(), X, y, { lr: [0.1, 0.2], depth: [3, 5] }, { nIter: 4, k: 2 });
    assert<Eq<typeof r.best.lr, 0.1 | 0.2>>();
    assert<Eq<typeof r.best.depth, 3 | 5>>();

    const est: CVEstimator = new LinearRegression();
    void est;
    const o: CVOpts = { k: 3, folds: 4 };
    void o;

    const lr = new LinearRegression();
    const blob = lr.serialize();
    LinearRegression.deserialize(blob);
    LinearRegression.deserialize(blob.buffer as ArrayBuffer);
    // @ts-expect-error a DataView is TypeError
    LinearRegression.deserialize(new DataView(new ArrayBuffer(4)));
    // @ts-expect-error a string is TypeError
    LinearRegression.deserialize("abc");
    // @ts-expect-error an Array is TypeError
    LinearRegression.deserialize([1, 2]);
    KMeans.deserialize(blob);
}
void main;

async function dynamicGrid() {
    const X = [[1], [2]];
    const y = [1, 2];
    const dyn: Record<string, number[]> = { a: [1, 2] };
    const r = await gridSearch((p) => { const n: number = p.a; void n; return new LinearRegression(); }, X, y, dyn);
    const best: number = r.best["a"] as number;
    void best;
    const ro: { a: readonly string[] } = { a: ["x"] };
    await randomSearch(() => new LinearRegression(), X, y, ro, { nIter: 1 });
}
void dynamicGrid;

async function predictShapes() {
    const lr = new LinearRegression();
    const X = [[1], [2]];
    const a = await lr.predict(X);
    assert<Eq<typeof a, number[]>>();
    const b = await lr.predict(X, undefined, undefined, { as: "f64" });
    assert<Eq<typeof b, Float64Array>>();
    const c = await lr.predict(new Float64Array(2), 2, 1, { as: undefined });
    assert<Eq<typeof c, number[]>>();
    const d = await lr.predict(new Float64Array(2), 2, 1, { as: "f64" });
    assert<Eq<typeof d, Float64Array>>();
    const dyn: { as?: "f64" } = Math.random() > 2 ? { as: "f64" } : {};
    const g = await lr.predict(X, undefined, undefined, dyn);
    assert<Eq<typeof g, number[] | Float64Array>>();
    // @ts-expect-error as is "f64" (another value is TypeError)
    await lr.predict(X, undefined, undefined, { as: "f32" });
    const e: CVEstimator = lr;
    void e;
    // @ts-expect-error predict must give a number[] (a Float64Array is TypeError)
    const f: CVEstimator = { fit() {}, predict: () => new Float64Array(1) };
    void f;
    await crossValScore(() => new LinearRegression(), X, [1, 2], { k: 2 });
}
void predictShapes;

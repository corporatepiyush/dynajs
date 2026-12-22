// covers: contract dyna:mathx.numopt dyna:mathx.NDArray -- numopt.ransac contract over NDArray and typed arrays
import { numopt, NDArray } from "dyna:mathx";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:mathx-ransac");

m.fn("numopt.ransac", (t) => {
    t.it("recovers a 2D line deterministically with refine and breaks ties by normalized MSAC loss", (a) => {
        const xs = [];
        const ys = [];
        for (let i = 0; i < 40; i++) {
            xs.push(i);
            ys.push(2.5 * i - 3.0);
        }
        const outliers = [[5, 99], [12, -50], [20, 200], [31, -120], [35, 10]];
        for (const [x, y] of outliers) { xs.push(x); ys.push(y); }

        const fit = (idx) => {
            a.expect(new Set(idx).size).toBe(2);
            const x0 = xs[idx[0]], y0 = ys[idx[0]];
            const x1 = xs[idx[1]], y1 = ys[idx[1]];
            if (x0 === x1) return null;
            const slope = (y1 - y0) / (x1 - x0);
            return { m: slope, b: y0 - slope * x0 };
        };
        const resBuf = new Float64Array(xs.length);
        const residuals = (model) => {
            for (let i = 0; i < xs.length; i++)
                resBuf[i] = ys[i] - (model.m * xs[i] + model.b);
            return resBuf;
        };
        const refine = (inliers) => {
            let sx = 0, sy = 0, sxx = 0, sxy = 0;
            for (const i of inliers) {
                sx += xs[i]; sy += ys[i]; sxx += xs[i] * xs[i]; sxy += xs[i] * ys[i];
            }
            const k = inliers.length;
            const slope = (k * sxy - sx * sy) / (k * sxx - sx * sx);
            return { m: slope, b: (sy - slope * sx) / k };
        };

        const r1 = numopt.ransac(xs.length, 2, fit, residuals, {
            threshold: 0.1, maxIter: 200, confidence: 0.999, seed: 42n, refine,
        });
        const r2 = numopt.ransac(xs.length, 2, fit, residuals, {
            threshold: 0.1, maxIter: 200, confidence: 0.999, seed: 42, refine,
        });
        a.expect(r1.success).toBe(true);
        a.expect(r1.inlierCount).toBe(40);
        a.expect(r1.inliers instanceof Uint32Array).toBe(true);
        a.expect(Math.abs(r1.model.m - 2.5) < 1e-9).toBe(true);
        a.expect(Math.abs(r1.model.b + 3.0) < 1e-9).toBe(true);
        a.expect(r1.iterations).toBe(r2.iterations);
        a.expect(r1.iterations < 200).toBe(true);
        a.expect(r1.score).toBe(r2.score);
        a.expect(Math.abs(r1.score - 5.0) < 1e-9).toBe(true);

        /* Real MSAC tie-break: same 3 inliers, "tight" wins over "loose" */
        let call = 0;
        const msac = numopt.ransac(3, 1, () => (call++ === 0 ? "loose" : "tight"),
            (mdl) => (mdl === "loose" ? [0.8, 0.8, 0.8] : [0.1, 0.1, 0.1]),
            { threshold: 1.0, maxIter: 2, seed: 7 });
        a.expect(msac.model).toBe("loose"); // early-stops at 100% inliers on iter 1
        let tcall = 0;
        const tie = numopt.ransac(4, 1, () => (tcall++ === 0 ? "loose" : "tight"),
            (mdl) => (mdl === "loose" ? [0.8, 0.8, 0.8, 5.0] : [0.1, 0.1, 0.1, 5.0]),
            { threshold: 1.0, maxIter: 2, seed: 7 });
        a.expect(tie.model).toBe("tight");
        a.expect(Math.abs(tie.score - (3 * 0.01 + 1.0)) < 1e-12).toBe(true);
    });

    t.it("handles extreme thresholds, refine policies, re-entrancy, and NDArray residuals", (a) => {
        /* threshold = 1e200 must NOT treat 1e250 as inlier; threshold = 1e-200 must NOT treat 1e-190 as inlier */
        const big = numopt.ransac(2, 1, () => 1, () => [0, 1e250], { threshold: 1e200, maxIter: 1 });
        a.expect(big.inlierCount).toBe(1);
        a.expect(Number.isFinite(big.score)).toBe(true);
        a.expect(Math.abs(big.score - 1.0) < 1e-12).toBe(true);

        const tiny = numopt.ransac(2, 1, () => 1, () => [0, 1e-190], { threshold: 1e-200, maxIter: 1 });
        a.expect(tiny.inlierCount).toBe(1);
        a.expect(Math.abs(tiny.score - 1.0) < 1e-12).toBe(true);

        /* refine returning worse model is discarded; null/undefined refine keeps original */
        const kept = numopt.ransac(4, 1, () => "good",
            (mdl) => (mdl === "good" ? [0, 0, 0, 5] : [0.9, 0.9, 0.9, 5]),
            { threshold: 1, maxIter: 1, refine: () => "worse" });
        a.expect(kept.model).toBe("good");
        const keptNull = numopt.ransac(4, 1, () => "good", () => NDArray.from([0, 0, 0, 5]),
            { threshold: 1, maxIter: 1, refine: () => null });
        a.expect(keptNull.model).toBe("good");
        const noRef = numopt.ransac(4, 1, () => "good", () => [0, 0, 0, 5],
            { threshold: 1, maxIter: 1, refine: null });
        a.expect(noRef.success).toBe(true);

        /* re-entrancy */
        const outer = numopt.ransac(3, 1, (idx) => {
            const inner = numopt.ransac(2, 1, () => 99, () => [0, 0], { threshold: 1, maxIter: 1 });
            a.expect(inner.model).toBe(99);
            idx[0] = 9999; // mutate copy
            return 1;
        }, () => [0, 0, 5], { threshold: 1, maxIter: 2 });
        a.expect(outer.success).toBe(true);
    });

    t.it("handles degenerate/minInliers failures, NaN residuals, error propagation, and strict validation", (a) => {
        const fail = numopt.ransac(10, 2, () => null, () => new Float64Array(10), { threshold: 1, maxIter: 5 });
        a.expect(fail.success).toBe(false);
        a.expect(fail.model).toBe(null);
        a.expect(fail.inlierCount).toBe(0);
        a.expect(fail.score).toBe(Infinity);

        const few = numopt.ransac(5, 2, () => 1, () => [0, 0, 5, 5, 5], { threshold: 1, maxIter: 3, minInliers: 4 });
        a.expect(few.success).toBe(false);
        a.expect(few.model).toBe(null);

        const nanRes = numopt.ransac(5, 2, () => ({}), () => [0, NaN, Infinity, 0.5, 5], {
            threshold: 1, maxIter: 3, minInliers: 2,
        });
        a.expect(nanRes.success).toBe(true);
        a.expect(nanRes.inlierCount).toBe(2);

        /* Pool-path swap-back verification across 100 iterations (must never duplicate or drop indices) */
        const seenPool = new Set();
        let pCalls = 0;
        const poolPath = numopt.ransac(6, 4, (idx) => {
            pCalls++;
            a.expect(new Set(idx).size).toBe(4);
            for (const v of idx) { a.expect(v < 6).toBe(true); seenPool.add(v); }
            return 1;
        }, () => [0, 0, 0, 0, 0, 5], { threshold: 1, maxIter: 100, confidence: 0.999999, seed: 11 });
        a.expect(poolPath.success).toBe(true);
        a.expect(pCalls > 10).toBe(true);
        a.expect(seenPool.size).toBe(6);

        /* Exact |residual| === threshold (inlier, loss=1.0), -Infinity outlier, falsy valid model (0) */
        const exactB = numopt.ransac(3, 1, () => 0, () => [1.0, -1.0, -Infinity], { threshold: 1.0, maxIter: 1 });
        a.expect(exactB.success).toBe(true);
        a.expect(exactB.model).toBe(0);
        a.expect(exactB.inlierCount).toBe(2);
        a.expect(Math.abs(exactB.score - 3.0) < 1e-12).toBe(true);

        /* Exact adaptive iter_limit check */
        const adap = numopt.ransac(10, 2, () => 1, () => [0, 0, 0, 0, 0, 0, 0, 0, 5, 5],
            { threshold: 1.0, maxIter: 100, confidence: 0.99, seed: 1 });
        const wantIter = Math.ceil(Math.log(1 - 0.99) / Math.log1p(-(0.8 * 0.8)));
        a.expect(adap.iterations).toBe(wantIter);

        /* Boundary s=64, n=255 (stack pool_buf) vs n=256 (rejection path), multi-iter */
        for (const n of [255, 256]) {
            const z = new Float64Array(n); z[n - 1] = 10;
            const r = numopt.ransac(n, 64, (idx) => { a.expect(new Set(idx).size).toBe(64); return 1; },
                () => z, { threshold: 1, maxIter: 5, seed: 3 });
            a.expect(r.success).toBe(true);
        }

        /* refine exact-tie replaces model, refine not called on fail, seed determinism/divergence */
        const refTie = numopt.ransac(4, 1, () => "orig", () => [0, 0, 0, 5],
            { threshold: 1, maxIter: 1, refine: () => "ref" });
        a.expect(refTie.model).toBe("ref");
        let refRan = false;
        const noRefFail = numopt.ransac(4, 1, () => null, () => [0, 0, 0, 0],
            { threshold: 1, maxIter: 2, refine: () => { refRan = true; return 1; } });
        a.expect(noRefFail.success).toBe(false);
        a.expect(refRan).toBe(false);
        for (const s of [0, 0n, 1n << 63n, (1n << 64n) - 1n, 9007199254740991])
            a.expect(numopt.ransac(5, 1, () => 1, () => [0, 0, 0, 0, 0], { threshold: 1, seed: s }).success).toBe(true);
        a.expect(() => numopt.ransac(5, 1, () => 1, () => [0, 0, 0, 0, 0], { threshold: 1, seed: 9007199254740992 })).toThrow(RangeError);
        Object.defineProperty(Object.prototype, "score", { configurable: true, set() { throw new Error("proto-set"); } });
        try { a.expect(numopt.ransac(3, 1, () => 1, () => [0, 0, 5], { threshold: 1, maxIter: 1 }).inlierCount).toBe(2); }
        finally { delete Object.prototype.score; }

        a.expect(() => numopt.ransac(3, 1, () => { throw new RangeError("fit-boom"); }, () => [0, 0, 0], { threshold: 1 })).toThrow(RangeError);
        a.expect(() => numopt.ransac(3, 1, () => 1, () => { throw new RangeError("res-boom"); }, { threshold: 1 })).toThrow(RangeError);
        a.expect(() => numopt.ransac(3, 1, () => 1, () => [0, 0, 0], { threshold: 1, refine: () => { throw new RangeError("ref-boom"); } })).toThrow(RangeError);
        a.expect(() => numopt.ransac(3, 1, () => 1, () => ({ length: 3, 0: 0, 1: 0, 2: 0 }), { threshold: 1 })).toThrow(TypeError);
        a.expect(() => numopt.ransac(3, 1, () => 1, () => new Uint16Array(3), { threshold: 1 })).toThrow(TypeError);

        a.expect(() => numopt.ransac(5, 6, () => 1, () => [], { threshold: 1 })).toThrow(RangeError);
        a.expect(() => numopt.ransac(70, 65, () => 1, () => [], { threshold: 1 })).toThrow(RangeError);
        a.expect(() => numopt.ransac(5, 2, () => 1, () => [], { threshold: 0 })).toThrow(RangeError);
        a.expect(() => numopt.ransac(5, 2, () => 1, () => [], { threshold: 1, confidence: 1 })).toThrow(RangeError);
        a.expect(() => numopt.ransac(5, 2, () => 1, () => [0, 0, 0, 0, 0], { threshold: 1, seed: -1n })).toThrow(/bigint seed/i);
        a.expect(() => numopt.ransac(5, 2, () => 1, () => [0, 0, 0, 0, 0], { threshold: 1, seed: 1n << 64n })).toThrow(/bigint seed/i);
        a.expect(() => numopt.ransac(5, 2, () => 1, () => [0, 0, 0, 0, 0], { threshold: 1, seed: -1 })).toThrow(/seed must be/i);
        a.expect(() => numopt.ransac(5, 2, () => 1, () => [0, 0, 0, 0, 0], { threshold: 1, seed: 1.5 })).toThrow(/seed must be/i);
        a.expect(() => numopt.ransac(5, 2, () => 1, () => [0, 0, 0, 0, 0], { threshold: 1, seed: NaN })).toThrow(RangeError);
        a.expect(() => numopt.ransac(5, 2, () => 1, () => [], { threshold: 1, bogus: 1 })).toThrow(TypeError);
        a.expect(() => numopt.ransac(5, 2, () => 1, () => [], null)).toThrow(TypeError);
        a.expect(() => numopt.ransac(5, 2, "bad", () => [], { threshold: 1 })).toThrow(TypeError);
        a.expect(() => numopt.ransac(5, 2, () => 1, () => [1, 2], { threshold: 1 })).toThrow(RangeError);
    });
});

m.run();

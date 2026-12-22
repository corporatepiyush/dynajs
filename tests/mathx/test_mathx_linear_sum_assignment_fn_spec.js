// covers: contract dyna:mathx.numopt dyna:mathx.NDArray -- numopt.linearSumAssignment contract over NDArray and arrays
import { numopt, NDArray } from "dyna:mathx";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:mathx-linear-sum-assignment");

m.fn("numopt.linearSumAssignment", (t) => {
    t.it("solves square, rectangular (wide/tall), maximize, empty, views, and huge finite costs", (a) => {
        const c = [[4, 1, 3], [2, 0, 5], [3, 2, 2]];
        const res = numopt.linearSumAssignment(c);
        a.expect(res.rowInd instanceof Uint32Array).toBe(true);
        a.expect(res.colInd instanceof Uint32Array).toBe(true);
        a.expect(Array.from(res.rowInd)).toEqual([0, 1, 2]);
        a.expect(Array.from(res.colInd)).toEqual([1, 0, 2]);
        a.expect(res.cost).toBe(5);

        a.expect(numopt.linearSumAssignment(c, undefined).cost).toBe(5);
        a.expect(numopt.linearSumAssignment(c, { maximize: true }).cost).toBe(11);

        const tall = numopt.linearSumAssignment([[10, 1], [2, 10], [10, 10]]);
        a.expect(Array.from(tall.rowInd)).toEqual([0, 1]);
        a.expect(Array.from(tall.colInd)).toEqual([1, 0]);
        a.expect(tall.cost).toBe(3);

        const tallMax = numopt.linearSumAssignment([[1, 10], [20, 2], [3, 4]], { maximize: true });
        a.expect(Array.from(tallMax.rowInd)).toEqual([0, 1]);
        a.expect(Array.from(tallMax.colInd)).toEqual([1, 0]);
        a.expect(tallMax.cost).toBe(30);

        const wide = numopt.linearSumAssignment([[10, 2, 10], [1, 10, 10]]);
        a.expect(Array.from(wide.rowInd)).toEqual([0, 1]);
        a.expect(Array.from(wide.colInd)).toEqual([1, 0]);
        a.expect(wide.cost).toBe(3);

        const wideMax = numopt.linearSumAssignment([[1, 20, 3], [10, 2, 4]], { maximize: true });
        a.expect(wideMax.cost).toBe(30);

        const one = numopt.linearSumAssignment([[7]]);
        a.expect(Array.from(one.rowInd)).toEqual([0]);
        a.expect(Array.from(one.colInd)).toEqual([0]);
        a.expect(one.cost).toBe(7);

        const ndF32 = new NDArray(new Float32Array([-5, -1, -2, -4]), [2, 2]);
        a.expect(numopt.linearSumAssignment(ndF32).cost).toBe(-9);

        const ndI32 = new NDArray(new Int32Array([4, 1, 2, 5]), [2, 2]);
        const nt = numopt.linearSumAssignment(ndI32.T);
        a.expect(Array.from(nt.colInd)).toEqual([1, 0]);
        a.expect(nt.cost).toBe(3);

        const huge1 = numopt.linearSumAssignment([
            [1e308, 1.1e308, Infinity],
            [1e308, Infinity, Infinity],
            [Infinity, Infinity, -1e308],
        ]);
        a.expect(Array.from(huge1.colInd)).toEqual([1, 0, 2]);
        a.expect(Math.abs(huge1.cost - 1.1e308) < 1e295).toBe(true);

        const huge2 = numopt.linearSumAssignment([
            [-1e308, 1e308, 1e308],
            [-1e308, 1e308, 1e308],
            [-1e308, Infinity, Infinity],
        ]);
        a.expect(huge2.colInd[2]).toBe(0);
        a.expect(Math.abs(huge2.cost - 1e308) < 1e295).toBe(true);

        a.expect(numopt.linearSumAssignment(c, { maximize: false }).cost).toBe(5);
        a.expect(numopt.linearSumAssignment(NDArray.zeros([3, 0], "float64")).rowInd.length).toBe(0);
        a.expect(numopt.linearSumAssignment(new NDArray(new Float16Array([4, 1, 2, 5]), [2, 2])).cost).toBe(3);
        a.expect(numopt.linearSumAssignment(new NDArray(new Uint8Array([4, 1, 2, 5]), [2, 2])).cost).toBe(3);
        Object.defineProperty(Object.prototype, "cost", { configurable: true, set() { throw new Error("proto-set"); } });
        try { a.expect(numopt.linearSumAssignment([[5]]).cost).toBe(5); }
        finally { delete Object.prototype.cost; }

        const forbid = numopt.linearSumAssignment([[Infinity, 2], [3, Infinity]]);
        a.expect(Array.from(forbid.colInd)).toEqual([1, 0]);
        a.expect(forbid.cost).toBe(5);

        for (const e of [NDArray.zeros([0, 3], "float64"), [[]], [[], []]]) {
            const empty = numopt.linearSumAssignment(e);
            a.expect(empty.rowInd.length).toBe(0);
            a.expect(empty.colInd.length).toBe(0);
            a.expect(empty.cost).toBe(0);
        }
    });

    t.it("rejects NaN, wrong-sign Infinity, infeasible, non-2D, detached, null opts, and bad opts", (a) => {
        a.expect(() => numopt.linearSumAssignment([[1, NaN], [2, 3]])).toThrow(/invalid numeric/i);
        a.expect(() => numopt.linearSumAssignment([[-Infinity, 1], [2, 3]])).toThrow(/invalid numeric/i);
        a.expect(() => numopt.linearSumAssignment([[Infinity, 1], [2, 3]], { maximize: true })).toThrow(/invalid numeric/i);
        a.expect(() => numopt.linearSumAssignment([[Infinity, Infinity], [1, 2]])).toThrow(/infeasible/i);
        a.expect(() => numopt.linearSumAssignment([[Infinity]])).toThrow(/infeasible/i);
        a.expect(() => numopt.linearSumAssignment([1, 2, 3])).toThrow(/2-D/i);
        a.expect(() => numopt.linearSumAssignment([[1]], null)).toThrow(TypeError);
        a.expect(() => numopt.linearSumAssignment([[1]], { maximize: 1 })).toThrow(/boolean/i);
        a.expect(() => numopt.linearSumAssignment([[1]], { bogus: true })).toThrow(TypeError);
        const det = new Float64Array(4);
        const ndDet = new NDArray(det, [2, 2]);
        det.buffer.transfer();
        a.expect(() => numopt.linearSumAssignment(ndDet)).toThrow(/detached/i);
        a.expect(() => numopt.linearSumAssignment(new NDArray(new Float64Array([1]), []))).toThrow(/2-D/i);
        a.expect(() => numopt.linearSumAssignment(NDArray.zeros([1, 2, 2], "float64"))).toThrow(/2-D/i);
        a.expect(() => numopt.linearSumAssignment([[1, 2], [3]])).toThrow(TypeError);
        a.expect(() => numopt.linearSumAssignment()).toThrow(/expected/i);
        a.expect(() => numopt.linearSumAssignment([[1]], {}, 1)).toThrow(/expected/i);
        const sab = new SharedArrayBuffer(32);
        const sabRes = numopt.linearSumAssignment(new NDArray(new Float64Array(sab), [2, 2]));
        a.expect(sabRes.cost).toBe(0);
        const rab = new ArrayBuffer(32, { maxByteLength: 64 });
        const ndRab = new NDArray(new Float64Array(rab), [2, 2]);
        rab.resize(16);
        a.expect(() => numopt.linearSumAssignment(ndRab)).toThrow();
    });
});

m.run();

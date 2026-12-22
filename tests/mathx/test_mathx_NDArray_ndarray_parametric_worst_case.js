// covers: contract dyna:mathx.NDArray -- NDArray bounds, bad arguments, detached and resized buffers
import { suite } from "../lib/kit.js";
import { returnsOrThrowsError, throwingCoercer, hostileProxy, detachedView } from "../lib/worstcase.js";
import { NDArray } from "dyna:mathx";

const t = suite("mathx-ndarray-worst-case-NDArray");
const HUGE = [-1, 1.5, NaN, Infinity, 2 ** 31, 2 ** 32, 2 ** 53];

t.test("a view outside its buffer is a RangeError", (a) => {
    for (const opts of [{ strides: [2] }, { offset: 1 }, { offset: -1 }, { strides: [-1] }]) a.throws(() => new NDArray(new Float64Array(4), [4], opts), RangeError, JSON.stringify(opts));
    a.throws(() => new NDArray(new Float64Array(4), [5]), RangeError);
    a.throws(() => new NDArray(new Float64Array(4), [2, 2], { strides: [2 ** 40, 1] }), RangeError);
});

t.test("shape products that overflow are refused", (a) => {
    for (const shape of [[2 ** 31, 2 ** 31], [2 ** 32, 2 ** 32], [2 ** 53]]) {
        for (const f of ["zeros", "ones"]) a.throws(() => NDArray[f](shape), undefined, f + " " + shape);
    }
});

t.test("bad arguments return or throw an Error", (a) => {
    const x = NDArray.arange(12).reshape(3, 4);
    for (const v of [...HUGE, "1", null, undefined, {}, throwingCoercer(new Error("m")), hostileProxy(new Error("m"))]) {
        for (const [n, f] of [["get", () => x.get(v, 0)], ["set", () => x.set(0, 0, v)], ["slice", () => x.slice([v, v, v])], ["transpose", () => x.transpose(v, 0)], ["reshape", () => x.reshape(v, 1)],
            ["broadcastTo", () => x.broadcastTo([v, 4])], ["expandDims", () => x.expandDims(v)], ["squeeze", () => x.squeeze(v)], ["astype", () => x.astype(v)], ["fill", () => x.fill(v)],
            ["zeros", () => NDArray.zeros(v)], ["eye", () => NDArray.eye(v)], ["arange", () => NDArray.arange(0, 1, v)], ["from", () => NDArray.from(v)]]) {
            if ((n === "zeros" || n === "eye") && typeof v === "number" && v >= 2 ** 20) continue;
            if (n === "arange" && typeof v === "number" && v > 0 && v < 1e-3) continue;
            returnsOrThrowsError(a, f, n + " " + typeof v);
        }
    }
    a.throws(() => new NDArray([[1], [1, 2]]), TypeError, "ragged");
    a.throws(() => x.slice([0, 1, 0]), undefined, "step 0");
    for (const args of [[0, NaN], [0, Infinity], [0, 1, 0]]) a.throws(() => NDArray.arange(...args), RangeError, "arange " + args);
});

t.test("detached, transferred and shrunk buffers", (a) => {
    const ops = [(x) => x.toArray(), (x) => x.get(0), (x) => x.set(0, 1), (x) => x.fill(1), (x) => x.copy(), (x) => x.astype("int8"), (x) => x.slice([0, 2, 1]), (x) => x.reshape(-1)];
    for (const [i, op] of ops.entries()) {
        for (const kill of [(b) => b.transfer(), (b) => b.resize(0)]) {
            const buf = new ArrayBuffer(800, { maxByteLength: 1600 }), x = new NDArray(new Float64Array(buf), [100]);
            kill(buf);
            returnsOrThrowsError(a, () => op(x), "op " + i);
        }
    }
    returnsOrThrowsError(a, () => new NDArray(detachedView()), "construct over detached");
});

await t.run();

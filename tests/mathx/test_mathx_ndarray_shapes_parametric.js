// covers: contract dyna:mathx.NDArray -- shapes: NDArray against nested lists
import "./data_ndarray_expression.js";
import { load } from "../lib/memory.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { NDArray } from "dyna:mathx";

const t = suite("mathx-ndarray-shapes-parametric");
const D = load("mathx/ndarray");
const arrays = D.arrays.filter((_, i) => i % sanScale(1, 4) === 0);
const each = (name, f) => t.test(name, (a) => {
    for (const [i, v] of arrays.entries()) {
        try { f(a, v, new NDArray(Float64Array.from(v.values), v.shape), "#" + i + " shape " + v.shape); }
        catch (e) { a.ok(false, "#" + i + " shape " + v.shape + " " + e.message); }
    }
});
const same = (a, nd, want, msg) => a.ok(deepEqual(nd.toArray(), want), msg);

each("broadcastTo, reshape, expandDims, squeeze", (a, v, x, m) => {
    same(a, x.broadcastTo(v.bshape), v.broadcast, "broadcast " + v.bshape + " " + m);
    same(a, x.reshape(...v.reshape), v.reshaped, "reshape " + v.reshape + " " + m);
    same(a, x.reshape(v.reshape), v.reshaped);
    a.deep(x.reshape(-1).shape, [v.values.length]);
    a.deep(Array.from(x.T.reshape(-1).copy().toTypedArray()).length, v.values.length);
    const e = x.expandDims(0);
    a.deep(e.shape, [1, ...v.shape]); a.deep(e.squeeze(0).shape, v.shape);
    a.deep(x.expandDims(-1).shape, [...v.shape, 1]);
});

await t.run();

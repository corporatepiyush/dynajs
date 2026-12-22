// covers: contract dyna:mathx.NDArray -- slice: NDArray against nested lists
import "./data_ndarray_expression.js";
import { load } from "../lib/memory.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { NDArray } from "dyna:mathx";

const t = suite("mathx-ndarray-slice-parametric");
const D = load("mathx/ndarray");
const arrays = D.arrays.filter((_, i) => i % sanScale(1, 4) === 0);
const each = (name, f) => t.test(name, (a) => {
    for (const [i, v] of arrays.entries()) {
        try { f(a, v, new NDArray(Float64Array.from(v.values), v.shape), "#" + i + " shape " + v.shape); }
        catch (e) { a.ok(false, "#" + i + " shape " + v.shape + " " + e.message); }
    }
});
const same = (a, nd, want, msg) => a.ok(deepEqual(nd.toArray(), want), msg);

each("slice follows NumPy bounds, negative steps and integer axes", (a, v, x, m) => {
    let ints = true;
    for (const [d, s] of v.specs.entries()) if (typeof s === "number" && (s >= v.shape[d] || s < -v.shape[d])) ints = false;
    if (!ints) return;
    const y = x.slice(...v.specs);
    a.deep(y.shape, v.sliceShape, "shape " + JSON.stringify(v.specs) + " " + m);
    a.deep(Array.from(y.copy().toTypedArray()), v.sliced, "values " + JSON.stringify(v.specs) + " " + m);
});

await t.run();

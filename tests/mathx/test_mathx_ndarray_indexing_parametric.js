// covers: contract dyna:mathx.NDArray -- indexing: NDArray against nested lists
import "./data_ndarray_expression.js";
import { load } from "../lib/memory.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { NDArray } from "dyna:mathx";

const t = suite("mathx-ndarray-indexing-parametric");
const D = load("mathx/ndarray");
const arrays = D.arrays.filter((_, i) => i % sanScale(1, 4) === 0);
const each = (name, f) => t.test(name, (a) => {
    for (const [i, v] of arrays.entries()) {
        try { f(a, v, new NDArray(Float64Array.from(v.values), v.shape), "#" + i + " shape " + v.shape); }
        catch (e) { a.ok(false, "#" + i + " shape " + v.shape + " " + e.message); }
    }
});
const same = (a, nd, want, msg) => a.ok(deepEqual(nd.toArray(), want), msg);

each("shape, size, ndim, get, set, contiguity", (a, v, x, m) => {
    a.deep(x.shape, v.shape); a.eq(x.size, v.values.length); a.eq(x.ndim, v.shape.length); a.eq(x.isContiguous, true);
    const last = v.shape.map((n) => n - 1);
    a.eq(x.get(...last), v.values.at(-1), m);
    a.eq(x.get(...v.shape.map(() => -1)), v.values.at(-1), "negative " + m);
    a.ok(x.set(...last, 7) === x); a.eq(x.data.at(-1), 7, "set writes through " + m);
    a.throws(() => x.get(...v.shape), RangeError);
    a.throws(() => x.get(...last, 0), RangeError);
});

await t.run();

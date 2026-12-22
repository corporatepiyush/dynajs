// covers: contract dyna:mathx.NDArray -- transpose: NDArray against nested lists
import "./data_ndarray_expression.js";
import { load } from "../lib/memory.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { NDArray } from "dyna:mathx";

const t = suite("mathx-ndarray-transpose-parametric");
const D = load("mathx/ndarray");
const arrays = D.arrays.filter((_, i) => i % sanScale(1, 4) === 0);
const each = (name, f) => t.test(name, (a) => {
    for (const [i, v] of arrays.entries()) {
        try { f(a, v, new NDArray(Float64Array.from(v.values), v.shape), "#" + i + " shape " + v.shape); }
        catch (e) { a.ok(false, "#" + i + " shape " + v.shape + " " + e.message); }
    }
});
const same = (a, nd, want, msg) => a.ok(deepEqual(nd.toArray(), want), msg);

each("transpose and T are views", (a, v, x, m) => {
    const y = x.transpose(...v.perm);
    same(a, y, v.transposed, "transpose " + v.perm + " " + m);
    same(a, x.transpose(v.perm), v.transposed, "transpose array form " + m);
    same(a, y.copy(), v.transposed, "copy of a view " + m);
    same(a, y.contiguous(), v.transposed, "contiguous " + m);
    same(a, x.T.T, x.toArray(), "double transpose " + m);
    a.ok(y.data === x.data, "no copy");
});

await t.run();

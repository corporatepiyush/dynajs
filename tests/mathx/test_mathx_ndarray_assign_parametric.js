// covers: contract dyna:mathx.NDArray -- assign: NDArray against nested lists
import "./data_ndarray_expression.js";
import { load } from "../lib/memory.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { NDArray } from "dyna:mathx";

const t = suite("mathx-ndarray-assign-parametric");
const D = load("mathx/ndarray");
const arrays = D.arrays.filter((_, i) => i % sanScale(1, 4) === 0);
const each = (name, f) => t.test(name, (a) => {
    for (const [i, v] of arrays.entries()) {
        try { f(a, v, new NDArray(Float64Array.from(v.values), v.shape), "#" + i + " shape " + v.shape); }
        catch (e) { a.ok(false, "#" + i + " shape " + v.shape + " " + e.message); }
    }
});
const same = (a, nd, want, msg) => a.ok(deepEqual(nd.toArray(), want), msg);

each("astype, fill, assign with overlap", (a, v, x, m) => {
    a.deep(Array.from(x.astype("int32").toTypedArray()), v.values);
    a.deep(Array.from(x.astype("uint8").toTypedArray()).length, v.values.length);
    a.deep(Array.from(x.astype("float32").toTypedArray()), v.values);
    const rev = v.shape.map(() => [null, null, -1]);
    x.assign(x.slice(...rev));
    a.deep(Array.from(x.data), [...v.values].reverse(), "overlapping assign " + m);
    a.ok(x.fill(3) === x); a.ok(x.data.every((q) => q === 3));
});

await t.run();

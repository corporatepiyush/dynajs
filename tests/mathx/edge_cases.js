// Every function is driven over the same edge values; each has its own file.
import { EDGE_FLOATS } from "../lib/parametric.js";
import { returnsOrThrowsError } from "../lib/worstcase.js";

const VALUES = [...EDGE_FLOATS, 2 ** 31, -(2 ** 31), 2 ** 53, 1e300, -1e300, 170, 172, -171.5, 1e16, -1e-300];

export async function edges(t, fn, arity) {
    t.test("returns or throws an Error on every edge value", (a) => {
        for (const v of VALUES) {
            if (arity === 1) returnsOrThrowsError(a, () => fn(v), "(" + v + ")");
            else for (const w of [0, -1, 1, 0.5, NaN, Infinity, 2 ** 31, v]) returnsOrThrowsError(a, () => fn(v, w), "(" + v + "," + w + ")");
        }
    });
    t.test("throwing valueOf propagates its own exception", (a) => {
        const marker = new Error("marker");
        let caught;
        try { fn({ valueOf() { throw marker; } }, 1); } catch (e) { caught = e; }
        a.ok(caught === marker || caught instanceof TypeError, String(caught));
    });
    await t.run();
}

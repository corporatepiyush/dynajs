// covers: contract dyna:semver.intersects -- every function and Range against vectors produced by node-semver
import "./data_semver.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as V from "dyna:semver";

const t = suite("semver-vectors-parametric-intersects");
const D = load("semver/semver");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 5) === 0);

t.test("intersects, on strings and Range objects, both directions", (a) => {
    for (const [x, y, want] of part(D.inter)) {
        const m = JSON.stringify(x) + " & " + JSON.stringify(y);
        a.eq(V.intersects(x, y), want === 1, m);
        a.eq(V.intersects(y, x), want === 1, "swapped " + m);
        a.eq(new V.Range(x).intersects(new V.Range(y)), want === 1, m);
        a.eq(V.intersects(new V.Range(x), y), want === 1, m);
    }
});

await t.run();

// covers: contract dyna:semver.compare -- every function and Range against vectors produced by node-semver
import "./data_semver.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as V from "dyna:semver";

const t = suite("semver-vectors-parametric-compare");
const D = load("semver/semver");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 5) === 0);

t.test("compare and its six predicates, both directions", (a) => {
    for (const [x, y, c] of part(D.pairs)) {
        const m = x + " vs " + y;
        a.eq(V.compare(x, y), c, m); a.eq(V.compare(y, x), 0 - c, m);
        a.eq(V.eq(x, y), c === 0, m); a.eq(V.neq(x, y), c !== 0, m);
        a.eq(V.gt(x, y), c > 0, m); a.eq(V.gte(x, y), c >= 0, m);
        a.eq(V.lt(x, y), c < 0, m); a.eq(V.lte(x, y), c <= 0, m);
    }
});

await t.run();

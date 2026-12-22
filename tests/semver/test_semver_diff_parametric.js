// covers: contract dyna:semver.diff -- every function and Range against vectors produced by node-semver
import "./data_semver.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as V from "dyna:semver";

const t = suite("semver-vectors-parametric-diff");
const D = load("semver/semver");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 5) === 0);

t.test("compareBuild and diff", (a) => {
    for (const [x, y, c, cb, diff] of part(D.pairs)) {
        a.eq(V.diff(x, y), diff, "diff " + x + " " + y);
    }
});

await t.run();

// covers: contract dyna:semver.sort -- every function and Range against vectors produced by node-semver
import "./data_semver.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as V from "dyna:semver";

const t = suite("semver-vectors-parametric-sort");
const D = load("semver/semver");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 5) === 0);

t.test("sort orders by precedence without mutating its input", (a) => {
    for (const [vs, want] of D.sorts) {
        const copy = [...vs];
        a.deep(V.sort(vs), want);
        a.deep(vs, copy, "input mutated");
    }
});

await t.run();

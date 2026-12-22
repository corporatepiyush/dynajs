// covers: contract dyna:semver.satisfies -- every function and Range against vectors produced by node-semver
import "./data_semver.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as V from "dyna:semver";

const t = suite("semver-vectors-parametric-satisfies");
const D = load("semver/semver");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 5) === 0);

t.test("satisfies, maxSatisfying, minSatisfying", (a) => {
    for (const [range, vs, bits, max, min] of part(D.ranges)) {
        for (let i = 0; i < vs.length; i++) a.eq(V.satisfies(vs[i], range), bits[i] === "1", JSON.stringify(range) + " " + vs[i]);
        a.eq(V.maxSatisfying(vs, range), max, "max " + range);
        a.eq(V.minSatisfying(vs, range), min, "min " + range);
    }
});

await t.run();

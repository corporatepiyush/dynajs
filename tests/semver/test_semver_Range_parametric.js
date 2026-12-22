// covers: contract dyna:semver.Range -- every function and Range against vectors produced by node-semver
import "./data_semver.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as V from "dyna:semver";

const t = suite("semver-vectors-parametric-Range");
const D = load("semver/semver");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 5) === 0);

t.test("Range: test, filter, max/min, source and setCount", (a) => {
    for (const [range, vs, bits, max, min] of part(D.ranges)) {
        const R = new V.Range(range);
        a.eq(R.source, range);
        a.ok(R.setCount >= 1 && R.setCount <= range.split("||").length, "setCount " + range);
        for (let i = 0; i < vs.length; i++) a.eq(R.test(vs[i]), bits[i] === "1", range + " " + vs[i]);
        a.deep(R.filter(vs), vs.filter((_, i) => bits[i] === "1"), "filter " + range);
        a.eq(R.maxSatisfying(vs), max); a.eq(R.minSatisfying(vs), min);
    }
});

await t.run();

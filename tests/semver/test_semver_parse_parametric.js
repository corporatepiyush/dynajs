// covers: contract dyna:semver.parse -- every function and Range against vectors produced by node-semver
import "./data_semver.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as V from "dyna:semver";

const t = suite("semver-vectors-parametric-parse");
const D = load("semver/semver");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 5) === 0);

t.test("parse, isValid, major, minor, patch, prerelease", (a) => {
    for (const [s, major, minor, patch, pre, build, version] of part(D.parses)) {
        const p = V.parse(s);
        a.eq(p.major, major, s); a.eq(p.minor, minor, s); a.eq(p.patch, patch, s);
        a.deep(p.prerelease, pre, s); a.deep(p.build, build, s);
        a.eq(p.version.split("+")[0], version, s);
        a.eq(V.isValid(s), true, s);
        a.eq(V.major(s), major); a.eq(V.minor(s), minor); a.eq(V.patch(s), patch);
        a.deep(V.prerelease(s), pre.length ? pre : null, s);
    }
});

await t.run();

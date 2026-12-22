// covers: contract dyna:semver.inc -- every function and Range against vectors produced by node-semver
import "./data_semver.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as V from "dyna:semver";

const t = suite("semver-vectors-parametric-inc");
const D = load("semver/semver");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 5) === 0);

t.test("inc for every release type, with and without an identifier", (a) => {
    for (const [v, rel, id, want] of part(D.incs)) a.eq(V.inc(v, rel, id === null ? undefined : id), want, v + " " + rel + " " + id);
});

await t.run();

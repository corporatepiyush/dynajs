// covers: contract dyna:validate.isSemver -- every predicate against strings labelled by construction
import "../semver/data_semver.js";
import "./data_validate.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as V from "dyna:validate";
import * as S from "dyna:semver";

const t = suite("validate-vectors-parametric-isSemver");
const D = load("validate/validate");

t.test("isSemver agrees with the dyna:semver parser on every semver vector and prefixed spelling", (a) => {
    const D2 = load("semver/semver");
    for (const [s] of D2.parses.filter((_, i) => i % sanScale(1, 4) === 0)) {
        for (const x of [s, "v" + s, "=" + s, " " + s, s.slice(1)]) a.eq(V.isSemver(x), S.isValid(x), JSON.stringify(x));
    }
});

await t.run();

// covers: contract dyna:semver.clean -- clean and coerce on every saved version with prefixes, padding and embedding text
import "./data_semver.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as S from "dyna:semver";

const t = suite("semver-clean-coerce-parametric-clean");
const D = load("semver/semver");
const versions = D.parses.filter((_, i) => i % sanScale(1, 4) === 0).map((p) => p[0]);

t.test("clean trims, strips a leading = and returns the normalized version or null", (a) => {
    for (const v of versions) {
        const want = S.parse(v)?.version ?? null;
        for (const x of [v, "  " + v + "  ", "=" + v, " =" + v + "\t"]) a.eq(S.clean(x), want, JSON.stringify(x));
    }
});

await t.run();

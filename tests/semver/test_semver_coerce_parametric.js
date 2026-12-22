// covers: contract dyna:semver.coerce -- clean and coerce on every saved version with prefixes, padding and embedding text
import "./data_semver.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as S from "dyna:semver";

const t = suite("semver-clean-coerce-parametric-coerce");
const D = load("semver/semver");
const versions = D.parses.filter((_, i) => i % sanScale(1, 4) === 0).map((p) => p[0]);

t.test("coerce takes the first run of digits as X.Y.Z", (a) => {
    for (const [i, v] of versions.entries()) {
        const x = i % 700, y = (i * 7) % 90, z = (i * 13) % 50;
        for (const [text, want] of [[`${x}`, `${x}.0.0`], [`v${x}.${y}`, `${x}.${y}.0`], [`release-${x}.${y}.${z}.tar.gz`, `${x}.${y}.${z}`], [`a ${x}.${y}.${z} b 9.9.9`, `${x}.${y}.${z}`]]) a.eq(S.coerce(text), want, text);
    }
    for (const s of ["", "abc", "v", "..", "-"]) a.eq(S.coerce(s), null, JSON.stringify(s));
});

await t.run();

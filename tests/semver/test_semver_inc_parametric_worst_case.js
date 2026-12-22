// covers: contract dyna:semver.inc -- malformed, oversized and hostile input to dyna:semver
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, returnsOrThrowsError } from "../lib/worstcase.js";
import * as V from "dyna:semver";

const t = suite("semver-worst-case-inc");
const UNARY = ["parse", "isValid", "clean", "coerce", "major", "minor", "patch", "prerelease"];
const BINARY = ["compare", "eq", "neq", "gt", "gte", "lt", "lte", "diff", "compareBuild", "satisfies", "intersects"];
const MALFORMED = ["", " ", "1", "1.2", "1.2.3.4", "01.2.3", "1.02.3", "1.2.03", "a.b.c", "1.2.x", "-1.2.3", "1.-2.3", "1.2.3-", "1.2.3+", "1.2.3-a..b",
    "1.2.3+a..b", "1.2.3-01", "1.2.3-a_b", "1.2.3-é", "1.2.3\0", "1.2.3 4", "v", "1..3", ".1.2", "1.2.3-+a", "9007199254740992.0.0",
    "0.9007199254740992.0", "0.0.9007199254740992", "99999999999999999999999.0.0", "１.２.３", "1.2.3\uD800"];

t.test("inc rejects an unknown release type", (a) => {
    for (const rel of ["", "Major", "pre", "patch ", "major\0", "build", "__proto__"]) a.throws(() => V.inc("1.2.3", rel), TypeError, JSON.stringify(rel));
});

await t.run();

// covers: contract dyna:semver.sort -- malformed, oversized and hostile input to dyna:semver
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, returnsOrThrowsError } from "../lib/worstcase.js";
import * as V from "dyna:semver";

const t = suite("semver-worst-case-sort");
const UNARY = ["parse", "isValid", "clean", "coerce", "major", "minor", "patch", "prerelease"];
const BINARY = ["compare", "eq", "neq", "gt", "gte", "lt", "lte", "diff", "compareBuild", "satisfies", "intersects"];
const MALFORMED = ["", " ", "1", "1.2", "1.2.3.4", "01.2.3", "1.02.3", "1.2.03", "a.b.c", "1.2.x", "-1.2.3", "1.-2.3", "1.2.3-", "1.2.3+", "1.2.3-a..b",
    "1.2.3+a..b", "1.2.3-01", "1.2.3-a_b", "1.2.3-é", "1.2.3\0", "1.2.3 4", "v", "1..3", ".1.2", "1.2.3-+a", "9007199254740992.0.0",
    "0.9007199254740992.0", "0.0.9007199254740992", "99999999999999999999999.0.0", "１.２.３", "1.2.3\uD800"];

t.test("sort and the *Satisfying functions reject non-arrays and hostile elements", (a) => {
    for (const bad of [undefined, null, 1, "1.0.0", {}]) {
        a.throws(() => V.sort(bad), TypeError, "sort " + String(bad));
        a.throws(() => V.maxSatisfying(bad, "*"), TypeError, "max " + String(bad));
    }
    const marker = new Error("marker");
    const list = ["1.0.0", "2.0.0"];
    Object.defineProperty(list, 1, { get() { throw marker; } });
    let caught;
    try { V.sort(list); } catch (e) { caught = e; }
    a.eq(caught, marker, "the element getter's own exception");
    returnsOrThrowsError(a, () => V.sort(["1.0.0", throwingCoercer(marker)]), "sort coercer");
    const shrinking = ["1.0.0", "2.0.0", "3.0.0"];
    Object.defineProperty(shrinking, 0, { get() { shrinking.length = 1; return "1.0.0"; } });
    returnsOrThrowsError(a, () => V.sort(shrinking), "sort while shrinking");
});

await t.run();

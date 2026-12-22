// covers: contract dyna:semver.Range -- malformed, oversized and hostile input to dyna:semver
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, returnsOrThrowsError } from "../lib/worstcase.js";
import * as V from "dyna:semver";

const t = suite("semver-worst-case-Range");
const UNARY = ["parse", "isValid", "clean", "coerce", "major", "minor", "patch", "prerelease"];
const BINARY = ["compare", "eq", "neq", "gt", "gte", "lt", "lte", "diff", "compareBuild", "satisfies", "intersects"];
const MALFORMED = ["", " ", "1", "1.2", "1.2.3.4", "01.2.3", "1.02.3", "1.2.03", "a.b.c", "1.2.x", "-1.2.3", "1.-2.3", "1.2.3-", "1.2.3+", "1.2.3-a..b",
    "1.2.3+a..b", "1.2.3-01", "1.2.3-a_b", "1.2.3-é", "1.2.3\0", "1.2.3 4", "v", "1..3", ".1.2", "1.2.3-+a", "9007199254740992.0.0",
    "0.9007199254740992.0", "0.0.9007199254740992", "99999999999999999999999.0.0", "１.２.３", "1.2.3\uD800"];

t.test("non-string arguments are a TypeError", (a) => {
    for (const bad of nonStrings()) {
        for (const n of UNARY) if (n !== "isValid") a.throws(() => V[n](bad), TypeError, n + " " + typeof bad);
        for (const n of BINARY) {
            a.throws(() => V[n](bad, "1.0.0"), TypeError, n + " lhs " + typeof bad);
            a.throws(() => V[n]("1.0.0", bad), TypeError, n + " rhs " + typeof bad);
        }
        a.throws(() => new V.Range(bad), TypeError, "Range " + typeof bad);
        a.throws(() => V.inc(bad, "patch"), TypeError, "inc");
    }
});

t.test("an invalid range is a TypeError from Range", (a) => {
    for (const g of ["not a range", ">>1.0.0", "1.0.0 - ", "- 2.0.0", "1.2.3.4", ">=", "~~1", "^1.2.3-", "1.0.0 ||| 2.0.0", "=<1.0.0", "1.0.0\0", "a.b.c"]) {
        a.throws(() => new V.Range(g), TypeError, JSON.stringify(g));
    }
});

t.test("very long versions and ranges return or throw, never hang or crash", (a) => {
    const n = sanScale(100000, 5000);
    for (const s of ["1.2.3-" + "a.".repeat(n) + "a", "1.2.3+" + "b".repeat(n), "1".repeat(n) + ".0.0", "1.2.3-" + "1".repeat(n),
        " ".repeat(n) + "1.2.3", "v".repeat(n) + "1.2.3"]) {
        for (const f of ["isValid", "clean", "coerce"]) returnsOrThrowsError(a, () => V[f](s), f + " length " + s.length);
    }
    for (const g of ["1.0.0 || ".repeat(sanScale(5000, 500)) + "2.0.0", ">=1.0.0 ".repeat(sanScale(5000, 500)), "^".repeat(n) + "1.0.0"]) {
        returnsOrThrowsError(a, () => new V.Range(g).test("1.0.0"), "range length " + g.length);
    }
});

await t.run();

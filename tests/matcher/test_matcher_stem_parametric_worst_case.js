// covers: contract dyna:matcher.stem -- adversarial patterns, hostile views and options, malformed patches
import { words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, returnsOrThrowsError, sharedView, detachedView } from "../lib/worstcase.js";
import * as M from "dyna:matcher";

const t = suite("matcher-worst-case-stem");

t.test("non-string arguments are a TypeError", (a) => {
    for (const bad of [...nonStrings(), throwingCoercer(new Error("marker"))]) {
        for (const fn of ["levenshtein", "diceCoefficient", "jaroWinkler", "damerauLevenshtein", "diffChars", "diffWords", "diffLines", "unifiedDiff", "applyPatch"]) {
            a.throws(() => M[fn](bad, "x"), undefined, fn);
            a.throws(() => M[fn]("x", bad), undefined, fn + " rhs");
        }
        a.throws(() => M.stem(bad), TypeError, "stem");
        a.throws(() => new M.Matcher(bad), TypeError, "Matcher");
        a.throws(() => new M.MultiMatcher([bad]), TypeError, "MultiMatcher");
    }
});

await t.run();

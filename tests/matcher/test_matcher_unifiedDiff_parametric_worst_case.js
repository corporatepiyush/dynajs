// covers: contract dyna:matcher.unifiedDiff -- adversarial patterns, hostile views and options, malformed patches
import { words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, returnsOrThrowsError, sharedView, detachedView } from "../lib/worstcase.js";
import * as M from "dyna:matcher";

const t = suite("matcher-worst-case-unifiedDiff");

t.test("diff step budget and context limits", (a) => {
    for (const s of [0, 1, 2 ** 31 - 1, 2 ** 53, 1.5, -1]) a.throws(() => M.diffChars("a", "b", { dyna: { maxSteps: s } }), undefined, "maxSteps " + s);
    for (const s of [2 ** 31, Infinity]) a.eq(M.diffChars("a", "b", { dyna: { maxSteps: s } }).length, 2, "maxSteps " + s);
    for (const c of [-1, 2 ** 30 + 1, 1.5, NaN]) a.throws(() => M.unifiedDiff("a", "b", { context: c }), undefined, "context " + c);
    for (const n of ["a\nb", "a\rb", "a\0b"]) a.throws(() => M.unifiedDiff("a", "b", { aName: n }), undefined, "aName " + JSON.stringify(n));
    a.throws(() => M.unifiedDiff("a", "b", { bogus: 1 }), TypeError);
    a.throws(() => M.diffLines("a", "b", { dyna: { bogus: 1 } }), TypeError);
});

await t.run();

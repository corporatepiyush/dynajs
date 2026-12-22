// covers: contract dyna:matcher.levenshtein -- adversarial patterns, hostile views and options, malformed patches
import { words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, returnsOrThrowsError, sharedView, detachedView } from "../lib/worstcase.js";
import * as M from "dyna:matcher";

const t = suite("matcher-worst-case-levenshtein");

t.test("levenshtein around the 64-bit block boundary", (a) => {
    for (const n of [1, 63, 64, 65, 127, 128, 129, 1000]) {
        const s = "abcd".repeat(Math.ceil(n / 4)).slice(0, n);
        a.eq(M.levenshtein(s, s), 0, "equal " + n);
        a.eq(M.levenshtein(s, ""), n);
        a.eq(M.levenshtein(s, "z".repeat(n)), n, "all differ " + n);
        a.eq(M.levenshtein(s, s + "z"), 1);
        a.eq(M.levenshtein("z" + s, s), 1);
    }
});

await t.run();

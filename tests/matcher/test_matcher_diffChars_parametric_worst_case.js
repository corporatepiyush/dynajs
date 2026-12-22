// covers: contract dyna:matcher.diffChars -- adversarial patterns, hostile views and options, malformed patches
import { words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, returnsOrThrowsError, sharedView, detachedView } from "../lib/worstcase.js";
import * as M from "dyna:matcher";

const t = suite("matcher-worst-case-diffChars");

t.test("wholly dissimilar large inputs still rebuild or refuse with RangeError", (a) => {
    const n = sanScale(60000, 6000);
    const x = "a".repeat(n), y = "b".repeat(n);
    try {
        const h = M.diffChars(x, y);
        a.eq(h.filter((d) => d.op !== 1).map((d) => d.text).join(""), x);
    } catch (e) { a.ok(e instanceof RangeError, String(e)); }
});

await t.run();

// covers: contract dyna:matcher.Matcher -- adversarial patterns, hostile views and options, malformed patches
import { words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, returnsOrThrowsError, sharedView, detachedView } from "../lib/worstcase.js";
import * as M from "dyna:matcher";

const t = suite("matcher-worst-case-Matcher");

t.test("periodic pattern and text: the quadratic shape still returns exact counts", (a) => {
    const n = sanScale(200000, 20000);
    const text = "a".repeat(n);
    for (const m of [1, 2, 31, 32, 33, 63, 64, 65, 1000]) for (const algo of ["kmp", "bmh"]) {
        a.eq(new M.Matcher("a".repeat(m), { algo }).countIn(text), n - m + 1, algo + " m=" + m);
        a.eq(new M.Matcher("b" + "a".repeat(m), { algo }).countIn(text), 0);
        a.eq(new M.Matcher("a".repeat(m) + "b", { algo }).firstIn(text), -1);
    }
});

t.test("empty pattern and empty pattern list", (a) => {
    returnsOrThrowsError(a, () => new M.Matcher("").allIn("abc"), "empty pattern");
    returnsOrThrowsError(a, () => new M.MultiMatcher([]).allIn("abc"), "no patterns");
    returnsOrThrowsError(a, () => new M.MultiMatcher(["", "a"]).allIn("abc"), "empty among patterns");
    for (const algo of ["", "KMP", "rk", "kmp\0"]) a.throws(() => new M.Matcher("a", { algo }), undefined, JSON.stringify(algo));
});

await t.run();

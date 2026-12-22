// covers: contract dyna:matcher.applyPatch -- adversarial patterns, hostile views and options, malformed patches
import { words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, returnsOrThrowsError, sharedView, detachedView } from "../lib/worstcase.js";
import * as M from "dyna:matcher";

const t = suite("matcher-worst-case-applyPatch");

t.test("malformed patches are SyntaxError, mismatching ones Error, text untouched", (a) => {
    const base = "a\nb\nc\n";
    for (const p of ["@@ bad @@\n", "@@ -1 +1 @@\n", "@@ -1,2 +1,2 @@\n a\n", "@@ -1 +1 @@\n?a\n", "@@ -x +1 @@\n a\n"]) a.throws(() => M.applyPatch(base, p), SyntaxError, JSON.stringify(p));
    for (const p of ["@@ -1 +1 @@\n-z\n+y\n", "@@ -9 +9 @@\n-a\n+b\n", "@@ -2 +2 @@\n-b\n+B\n@@ -1 +1 @@\n-a\n+A\n"]) a.throws(() => M.applyPatch(base, p), Error, JSON.stringify(p));
    a.eq(M.applyPatch(base, ""), base);
});

t.test("every truncation and byte change of a real patch applies or throws an Error", (a) => {
    const x = "one\ntwo\nthree\nfour\nfive\nsix\nseven", y = "one\n2\nthree\nfour\nfive\n6\nseven\neight\n";
    const p = M.unifiedDiff(x, y, { context: 1 });
    for (let n = 0; n <= p.length; n++) returnsOrThrowsError(a, () => M.applyPatch(x, p.slice(0, n)), "cut " + n);
    const A = "0123456789,@ -+\n\\abc";
    for (const [i, [w, c]] of words("matcher/patch_mutants", sanScale(8000, 1500), 2).entries()) {
        const at = w % p.length;
        returnsOrThrowsError(a, () => M.applyPatch(x, p.slice(0, at) + A[c % A.length] + p.slice(at + 1)), "mutant " + i);
    }
});

await t.run();

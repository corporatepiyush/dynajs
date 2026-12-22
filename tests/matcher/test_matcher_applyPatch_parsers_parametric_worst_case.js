// covers: contract dyna:matcher.applyPatch -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, join } from "../lib/grammar.js";
import { applyPatch } from "dyna:matcher";

const t = suite("matcher-parsers-worst-case-applyPatch");

// input grammars
const diffLine = (r) => r.pick([" ", "-", "+", "+", "-", "\\", "", "?"]) + r.pick(["a", "b", "c", "", "é", "--- x", "@@"]);
const patch = (r) => r.pick(["", "--- a\n+++ b\n", "diff --git a/x b/x\nindex 1..2\n--- a/x\n+++ b/x\n", "--- /dev/null\n+++ b\n"]) + join(r, r.int(4), () => "@@ -" + r.int(9) + r.pick(["", "," + r.int(5), "," + r.u32()]) + " +" + r.int(9) + r.pick(["", "," + r.int(5)]) + " @@\n" + join(r, r.int(6), () => diffLine(r), "\n"), "\n") + r.pick(["", "\n", "\n\\ No newline at end of file\n"]);

parserCase(t, "matcher.applyPatch", "text", sanScale(30000, 3000), 1000, patch, (v) => applyPatch("a\nb\nc\n\u00e9\n", v));

await t.run();

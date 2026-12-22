// covers: contract dyna:semver.Range -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, join } from "../lib/grammar.js";
import * as V from "dyna:semver";

const t = suite("semver-parsers-worst-case-Range");

// input grammars
const semver = (r) => r.pick(["", "v", "=", " "]) + r.times(r.bool(8) ? r.int(6) : 3, () => r.pick([String(r.int(20)), "0", "01", "9007199254740991", "9007199254740992", "x", ""])).join(".") + r.pick(["", "-" + join(r, 1 + r.int(4), () => r.pick(["alpha", "0", "01", "1", "a-b", ""]), ".")]) + r.pick(["", "+" + join(r, 1 + r.int(3), () => r.pick(["b", "001", "sha", ""]), ".")]);

parserCase(t, "semver.Range", "text", sanScale(30000, 3000), 1000, (r) => join(r, 1 + r.int(4), () => r.pick(["", "^", "~", ">=", "<", "=", ">= "]) + semver(r), r.pick([" ", " || ", " - ", "||", ","])), (v) => new V.Range(v).test("1.2.3"));

await t.run();

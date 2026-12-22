// covers: contract dyna:semver.* -- dyna:semver.SemVer: parsers on generated valid, damaged and unstructured input, bui
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, join } from "../lib/grammar.js";
import * as V from "dyna:semver";

const t = suite("semver-parsers-worst-case-SemVer");

// input grammars
const semver = (r) => r.pick(["", "v", "=", " "]) + r.times(r.bool(8) ? r.int(6) : 3, () => r.pick([String(r.int(20)), "0", "01", "9007199254740991", "9007199254740992", "x", ""])).join(".") + r.pick(["", "-" + join(r, 1 + r.int(4), () => r.pick(["alpha", "0", "01", "1", "a-b", ""]), ".")]) + r.pick(["", "+" + join(r, 1 + r.int(3), () => r.pick(["b", "001", "sha", ""]), ".")]);

parserCase(t, "semver.SemVer.parse", "text", sanScale(10000, 1000), 1000, semver, (v) => V.parse(v));

await t.run();

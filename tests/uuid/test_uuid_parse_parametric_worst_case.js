// covers: contract dyna:uuid.parse -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, u } from "../lib/grammar.js";
import * as U from "dyna:uuid";

const t = suite("uuid-parsers-worst-case-parse");

// input grammars
const uuid = (r) => { const h = (n) => r.times(n, () => r.int(16).toString(16)).join(""); const u = h(8) + "-" + h(4) + "-" + r.int(10) + h(3) + "-" + r.pick("89ab0f") + h(3) + "-" + h(12); return r.pick([u, u.toUpperCase(), u.replace(/-/g, ""), "{" + u + "}", "urn:uuid:" + u, "0".repeat(8) + "-0000-0000-0000-000000000000"]); };

parserCase(t, "uuid.parse", "text", sanScale(3000, 300), 1000, uuid, (v) => U.parse(v));

await t.run();

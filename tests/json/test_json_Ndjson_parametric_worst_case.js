// covers: contract dyna:json.Ndjson -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, deepJson, join, json } from "../lib/grammar.js";
import { Ndjson } from "dyna:json";
import { Pointer } from "dyna:json";

const t = suite("json-parsers-worst-case-Ndjson");

// input grammars
const ndjson = (r) => join(r, r.int(8), () => r.pick([json(r), json(r), "", "  ", "{", deepJson(r, 256)]), r.pick(["\n", "\r\n"]));
const over = (alphabet, group = 1, pad = "") => (r) => { const n = r.pick([r.int(8), r.int(64), r.int(64), r.bool(500) ? 4097 + r.int(3) : r.int(200)]); let s = r.times(n - (n % group) + (r.bool(5) ? r.int(group) : 0), () => r.pick(alphabet)).join(""); if (pad && r.bool()) s += pad.repeat(r.int(7)); return s; };

parserCase(t, "json.Ndjson.parse", "text", sanScale(10000, 1000), 1000, ndjson, (v) => Ndjson.parse(v));

await t.run();

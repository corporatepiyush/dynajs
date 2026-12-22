// covers: contract dyna:json.Pointer -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, deepJson, join, json } from "../lib/grammar.js";
import { Ndjson } from "dyna:json";
import { Pointer } from "dyna:json";

const t = suite("json-parsers-worst-case-Pointer");

// input grammars
const ndjson = (r) => join(r, r.int(8), () => r.pick([json(r), json(r), "", "  ", "{", deepJson(r, 256)]), r.pick(["\n", "\r\n"]));
const over = (alphabet, group = 1, pad = "") => (r) => { const n = r.pick([r.int(8), r.int(64), r.int(64), r.bool(500) ? 4097 + r.int(3) : r.int(200)]); let s = r.times(n - (n % group) + (r.bool(5) ? r.int(group) : 0), () => r.pick(alphabet)).join(""); if (pad && r.bool()) s += pad.repeat(r.int(7)); return s; };

parserCase(t, "json.Pointer.unescape", "text", sanScale(3000, 300), 1000, over("ab/~01~2"), (v) => Pointer.unescape(v));

await t.run();

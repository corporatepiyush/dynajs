// covers: contract dyna:csv.parse -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, NUM, TEXT, join } from "../lib/grammar.js";
import * as C from "dyna:csv";

const t = suite("csv-parsers-worst-case-parse");

// input grammars
const csv = (r) => { const d = r.pick([",", ",", ",", ";", "\t"]), w = r.int(6); return join(r, r.int(10), () => r.times(r.bool(8) ? r.int(9) : w, () => r.pick([TEXT(r, 8), "\"" + TEXT(r, 8).replace(/"/g, "\"\"") + "\"", NUM(r), "", "\"", "a\"b", " \"q\" "])).join(d), r.pick(["\n", "\r\n", "\r"])) + r.pick(["", "\n"]); };

parserCase(t, "csv.parse", "text", sanScale(30000, 3000), 1000, csv, (v) => C.parse(v));

await t.run();

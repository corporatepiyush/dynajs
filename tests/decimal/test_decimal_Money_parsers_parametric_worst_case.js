// covers: contract dyna:decimal.Money -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, join } from "../lib/grammar.js";
import { Money } from "dyna:decimal";

const t = suite("decimal-parsers-worst-case-Money");

// input grammars
const money = (r) => r.pick(["", "-", "+", "(", "$"]) + join(r, 1 + r.int(4), () => String(r.int(1000)), r.pick([",", ",", ".", " ", "'"])) + r.pick(["", "." + r.int(1000), ".00", ".005", ")", "."]);

parserCase(t, "decimal.Money.fromString", "text", sanScale(3000, 300), 1000, money, (v) => Money.fromString(v, "USD"));

await t.run();

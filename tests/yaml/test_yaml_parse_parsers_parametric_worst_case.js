// covers: contract dyna:yaml.parse -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, NUM, TEXT, WORD, depth, join } from "../lib/grammar.js";
import * as Y from "dyna:yaml";

const t = suite("yaml-parsers-worst-case-parse");

// input grammars
const yamlScalar = (r) => r.pick([NUM(r), "true", "no", "null", "~", "2024-01-01", JSON.stringify(TEXT(r, 10)), "'" + TEXT(r, 8).replace(/'/g, "''") + "'", "plain text", "*a", "&a x", "!!str 1", "!t v", "|\n  b\n  c", ">-\n  f", ".inf", "<<", "", "0:30"]);
const yamlBlock = (r, d, pad) => (d > 3 || r.bool(3) ? yamlScalar(r) : r.bool() ? join(r, 1 + r.int(4), () => pad + "- " + yamlBlock(r, d + 1, pad + "  ").replace(/^ +/, ""), "\n") : join(r, 1 + r.int(4), () => pad + r.pick(["a", "b", "<<", "? k", "\"q\"", "[x]", "{y: 1}", "__proto__"]) + ": " + (r.bool() ? "\n" + yamlBlock(r, d + 1, pad + "  ") : yamlScalar(r)), "\n"));
const yamlFlow = (r, d = 0) => (d > 3 || r.bool() ? yamlScalar(r).replace(/\n/g, " ") : r.bool() ? "[" + join(r, r.int(5), () => yamlFlow(r, d + 1), ", ") + "]" : "{" + join(r, r.int(5), () => WORD(r) + ": " + yamlFlow(r, d + 1), ", ") + "}");
const yaml = (r) => (r.bool(300) ? r.pick(["[", "{a: ", "- "]).repeat(depth(r, 256)) : r.bool(12) ? "a: &a [x,x,x,x,x,x,x,x]\nb: &b [*a,*a,*a,*a,*a,*a,*a,*a]\nc: &c [*b,*b,*b,*b,*b,*b,*b,*b]\nd: [*c,*c,*c,*c]" : (r.bool(8) ? "%YAML 1.2\n---\n" : "") + join(r, 1 + r.int(3) * r.int(2), () => (r.bool(3) ? yamlFlow(r) : yamlBlock(r, 0, "")), "\n---\n") + r.pick(["", "\n", "\n...\n"]));

parserCase(t, "yaml.parse", "text", sanScale(50000, 5000), 1000, yaml, (v) => Y.parse(v));

await t.run();

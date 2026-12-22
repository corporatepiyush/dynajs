// covers: contract dyna:config.FrontMatter -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, NUM, TEXT, WORD, depth, join, ws } from "../lib/grammar.js";
import { TOML } from "dyna:config";
import { INI } from "dyna:config";
import { Env } from "dyna:config";
import { FrontMatter } from "dyna:config";

const t = suite("config-parsers-worst-case-FrontMatter");

// input grammars
const tomlDate = (r) => r.pick(["1979-05-27T07:32:00Z", "1979-05-27 07:32:00.999999+09:30", "1979-05-27", "07:32:00", "2024-02-30", "0000-00-00T00:00:00"]);
const tomlValue = (r, d = 0) => (d > 2 || r.bool() ? r.pick([NUM(r), "true", "false", JSON.stringify(TEXT(r, 12)), "'" + TEXT(r, 8).replace(/['\n\r]/g, "") + "'", "\"\"\"" + TEXT(r, 20) + "\"\"\"", "'''" + TEXT(r, 20) + "'''", tomlDate(r), "0xDEAD_beef", "1_000.000_1", "inf", "-nan"]) : r.bool() ? "[" + join(r, r.int(4), () => ws(r) + tomlValue(r, d + 1), ",") + "]" : "{" + join(r, r.int(4), () => tomlKey(r) + "=" + tomlValue(r, d + 1), ", ") + "}");
const tomlKey = (r) => r.pick(["a", "b", "c", "a.b", "\"q k\"", "'l'", "1", "-", "__proto__", "a . b"]);
const toml = (r) => join(r, r.int(8), () => r.pick([() => tomlKey(r) + " = " + tomlValue(r), () => "[" + tomlKey(r) + "]", () => "[[" + tomlKey(r) + "]]", () => "# " + TEXT(r), () => ""])(), r.pick(["\n", "\r\n"]));
const ini = (r) => join(r, r.int(10), () => r.pick([() => "[" + WORD(r) + "]", () => WORD(r) + r.pick(["=", " = ", ":"]) + r.pick([TEXT(r), NUM(r), "\"" + TEXT(r) + "\""]), () => WORD(r) + "[]=" + NUM(r), () => r.pick([";", "#"]) + TEXT(r), () => WORD(r), () => "[" + WORD(r)])(), r.pick(["\n", "\r\n"]));
const env = (r) => join(r, r.int(10), () => r.pick(["export ", ""]) + r.pick(["A", "B_1", "1C", "a.b", "", "PATH", "__proto__"]) + r.pick(["=", " = ", "="]) + r.pick([TEXT(r), "\"" + TEXT(r) + "\\n\"", "'" + TEXT(r) + "'", "\"unterminated", "${A}", "$B_1", "`x`"]), "\n");
const yamlScalar = (r) => r.pick([NUM(r), "true", "no", "null", "~", "2024-01-01", JSON.stringify(TEXT(r, 10)), "'" + TEXT(r, 8).replace(/'/g, "''") + "'", "plain text", "*a", "&a x", "!!str 1", "!t v", "|\n  b\n  c", ">-\n  f", ".inf", "<<", "", "0:30"]);
const yamlBlock = (r, d, pad) => (d > 3 || r.bool(3) ? yamlScalar(r) : r.bool() ? join(r, 1 + r.int(4), () => pad + "- " + yamlBlock(r, d + 1, pad + "  ").replace(/^ +/, ""), "\n") : join(r, 1 + r.int(4), () => pad + r.pick(["a", "b", "<<", "? k", "\"q\"", "[x]", "{y: 1}", "__proto__"]) + ": " + (r.bool() ? "\n" + yamlBlock(r, d + 1, pad + "  ") : yamlScalar(r)), "\n"));
const yamlFlow = (r, d = 0) => (d > 3 || r.bool() ? yamlScalar(r).replace(/\n/g, " ") : r.bool() ? "[" + join(r, r.int(5), () => yamlFlow(r, d + 1), ", ") + "]" : "{" + join(r, r.int(5), () => WORD(r) + ": " + yamlFlow(r, d + 1), ", ") + "}");
const yaml = (r) => (r.bool(300) ? r.pick(["[", "{a: ", "- "]).repeat(depth(r, 256)) : r.bool(12) ? "a: &a [x,x,x,x,x,x,x,x]\nb: &b [*a,*a,*a,*a,*a,*a,*a,*a]\nc: &c [*b,*b,*b,*b,*b,*b,*b,*b]\nd: [*c,*c,*c,*c]" : (r.bool(8) ? "%YAML 1.2\n---\n" : "") + join(r, 1 + r.int(3) * r.int(2), () => (r.bool(3) ? yamlFlow(r) : yamlBlock(r, 0, "")), "\n---\n") + r.pick(["", "\n", "\n...\n"]));

parserCase(t, "config.FrontMatter.split", "text", sanScale(3000, 300), 1000, (r) => r.pick(["---", "+++", "--", ""]) + "\n" + (r.bool() ? toml(r) : yaml(r)) + "\n" + r.pick(["---", "+++", "...", ""]) + "\n" + TEXT(r), (v) => FrontMatter.split(v));

await t.run();

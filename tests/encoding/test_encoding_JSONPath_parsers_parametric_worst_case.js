// covers: contract dyna:encoding.JSONPath -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, NUM, TEXT, cat, deepJson, enc, join, rbytes } from "../lib/grammar.js";
import * as E from "dyna:encoding";

const t = suite("encoding-parsers-worst-case-JSONPath");

// input grammars
const json5Leaf = (r) => r.pick([NUM(r), "'" + TEXT(r, 8).replace(/['\\\n\r]/g, "") + "'", "Infinity", "-Infinity", "NaN", "0X" + r.u32().toString(16), "// c\n1", "/* c */2", "\"a\\\nb\"", "\"\\x41\\v\\0\"", "null", "true"]);
const json5 = (r, d = 0) => (r.bool(300) ? deepJson(r, 256) : d > 3 || r.bool() ? json5Leaf(r) : r.bool() ? "[" + join(r, r.int(5), () => json5(r, d + 1), ",") + r.pick(["", ","]) + "]" : "{" + join(r, r.int(5), () => r.pick(["a", "_b", "$c", "é", "'k k'", "\"q\"", "if", "__proto__"]) + ":" + json5(r, d + 1), ",") + r.pick(["", ","]) + "}");
const over = (alphabet, group = 1, pad = "") => (r) => { const n = r.pick([r.int(8), r.int(64), r.int(64), r.bool(500) ? 4097 + r.int(3) : r.int(200)]); let s = r.times(n - (n % group) + (r.bool(5) ? r.int(group) : 0), () => r.pick(alphabet)).join(""); if (pad && r.bool()) s += pad.repeat(r.int(7)); return s; };
const varint = (r) => cat(new Array(r.int(12)).fill(0).map(() => 0x80 | r.int(128)), r.bool(6) ? [] : [r.int(128)], rbytes(r, r.int(3)));
const charsets = (r) => r.pick([() => enc(TEXT(r, 40)), () => cat([0xef, 0xbb, 0xbf], rbytes(r, r.int(20))), () => cat([0xff, 0xfe], rbytes(r, r.int(20))), () => cat([0xfe, 0xff], rbytes(r, r.int(20))), () => rbytes(r, r.int(64))])();

parserCase(t, "encoding.JSONPath", "text", sanScale(30000, 3000), 1000, (r) => "$" + join(r, r.int(6), () => r.pick([".a", "..a", "['a']", "[0]", "[-1]", "[1:2:3]", "[*]", ".*", "[?@.a>1]", "[?(@.a=='x' && !@.b)]", "[?length(@)>0]", "[", "]", "..", "[,]", "['\\u0041']", "[" + NUM(r) + "]"]), ""), (v) => new E.JSONPath(v).all({ a: [1, { b: "x" }] }));

await t.run();

// covers: contract dyna:url.URL -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, TEXT, WORD, join, u, ws } from "../lib/grammar.js";
import * as U from "dyna:url";

const t = suite("url-parsers-worst-case-URL");

// input grammars
const two = (r, max) => String(r.int(max)).padStart(2, "0");
const v4 = (r) => r.times(4, () => r.pick([String(r.int(300)), "0", "255", "256", "01", "0x1"])).join(".");
const v6 = (r) => { const g = r.times(r.bool(6) ? r.int(11) : 8, () => r.u32().toString(16).slice(0, 1 + r.int(5))); if (r.bool()) g.splice(r.int(g.length + 1), r.int(4), ""); return g.join(":") + r.pick(["", "", "%eth0", "::" + v4(r), ":" + v4(r)]); };
const label = (r) => r.pick(["a", "xn--nxasmq6b", "xn--", "xn--a", "bücher", "ß", "ς", "a-", "-a", "ab--cd", "1", "", "中国", "أ1", "\u200d", "a".repeat(63), "a".repeat(64), "ex\u00adample", "ＡＢＣ"]);
const domain = (r) => join(r, 1 + r.int(5), () => label(r), r.pick([".", ".", "。", "．"])) + r.pick(["", "."]);
const punycode = (r) => r.pick(["", TEXT(r, 8).replace(/[^\x20-\x7e]/g, "") + "-"]) + r.times(r.int(40), () => r.pick("abcdefghijklmnopqrstuvwxyz0123456789-9z")).join("") + (r.bool(200) ? "a".repeat(r.pick([1023, 1024, 1025])) : "");
const pct = (r) => r.pick(["%" + two(r, 100), "%C3%A9", "%ED%A0%80", "%F4%90%80%80", "%C0%AF", "%", "%z", "+", "&", "=", ";", TEXT(r, 4), WORD(r)]);
const form = (r) => join(r, r.int(12), () => pct(r), "");

parserCase(t, "url.URL", "text", sanScale(50000, 5000), 1000, (r) => r.pick(["http:", "https:", "ws:", "file:", "a:", "", ":"]) + r.pick(["//", "/", "\\\\", ""]) + r.pick(["", "u:p@", "@", ":@"]) + r.pick([domain(r), v4(r), "[" + v6(r) + "]", "%41", ""]) + r.pick(["", ":" + r.int(70000), ":"]) + "/" + form(r) + r.pick(["", "?" + form(r), "#" + form(r)]), (v) => new U.URL(v));

await t.run();

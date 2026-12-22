// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0x7a41);
const pick = (a) => a[r.int(a.length)];
const ATOM = ["a", "B", " ", "  ", ":", ": ", " #", "#", "-", "- ", "?", "{", "}", "[", "]", ",", "&", "*", "!", "|", ">", "'", "\"", "%", "@", "`",
    "\\", "\t", "\n", "é", "中", "😀", "0", "1", ".", "~", "=", "<<"];
const WORDS = ["", "null", "Null", "~", "true", "False", "1", "-1", "1.5", "0x1f", "0o17", ".inf", ".nan", "1e3", "yes", "no", "---", "...", " lead", "trail ", "2001-01-01", "+1", "012"];
const str = () => (r.int(5) === 0 ? pick(WORDS) : Array.from({ length: r.int(r.int(15) === 0 ? 120 : 8) }, () => pick(ATOM)).join(""));
const num = () => pick([0, 1, -1, 2 ** 31, -(2 ** 31), 2 ** 53 - 1, -(2 ** 53 - 1), r.int(100000), -r.int(100000), 0.5, -2.25, 1e21, 1.5e-7, r() / 1024]);
function value(d) {
    const k = r.int(d > 3 ? 4 : 7);
    if (k === 0) return pick([null, true, false]);
    if (k === 1) return num();
    if (k <= 3) return str();
    if (k === 4) return Array.from({ length: r.int(5) }, () => value(d + 1));
    return table(d + 1);
}
const key = () => (r.int(4) === 0 ? str() : pick("abcdefg") + r.int(100));
const table = (d) => Object.fromEntries(Array.from({ length: r.int(5) }, () => [key(), value(d)]));

const yaml = [];
for (let i = 0; i < 1500; i++) {
    const v = JSON.parse(JSON.stringify(value(0)));
    yaml.push({ v, json: JSON.stringify(v), pretty: JSON.stringify(v, null, 1 + r.int(4)) });
}
put("yaml/yaml", ({ cases: yaml }));

// TOML: the same value written with basic strings, inline tables and arrays, then again with [headers]
const basic = (s) => JSON.stringify(s).replace(/\x7f/g, "\\u007F");
const bare = (k) => (/^[A-Za-z0-9_-]+$/.test(k) ? k : basic(k));
const tomlNum = (n) => (Number.isSafeInteger(n) ? String(n) : /[.e]/.test(String(n)) ? String(n) : n + ".0");
const inline = (v) => Array.isArray(v) ? "[" + v.map(inline).join(", ") + "]"
    : v !== null && typeof v === "object" ? "{" + Object.entries(v).map(([k, x]) => bare(k) + " = " + inline(x)).join(", ") + "}"
    : typeof v === "string" ? basic(v) : typeof v === "number" ? tomlNum(v) : String(v);
const noNull = (v) => Array.isArray(v) ? v.filter((x) => x !== null).map(noNull) : v && typeof v === "object"
    ? Object.fromEntries(Object.entries(v).filter(([, x]) => x !== null).map(([k, x]) => [k, noNull(x)])) : v;
const isTable = (v) => v && typeof v === "object" && !Array.isArray(v);
function sections(t, path, out) {
    for (const [k, v] of Object.entries(t)) if (!isTable(v)) out.push(bare(k) + " = " + inline(v));
    for (const [k, v] of Object.entries(t)) if (isTable(v)) { const p = [...path, bare(k)]; out.push("", "[" + p.join(".") + "]"); sections(v, p, out); }
    return out;
}
const toml = [];
while (toml.length < 1200) {
    const v = noNull(table(0));
    toml.push({ v, inline: Object.entries(v).map(([k, x]) => bare(k) + " = " + inline(x)).join("\n"), sections: sections(v, [], []).join("\n") + "\n" });
}
put("config/toml", ({ cases: toml }));

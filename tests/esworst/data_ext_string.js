// Builds the String extension reference data in memory; importing the module is what builds it.
import { tools, emit } from "./gen_lib.mjs";
import { Buffer } from "../lib/memory.js";

const { r, pick, times, fn } = tools(0x5712);
const num = (v) => ({ $num: String(v) });
const ASCII = ["a", "b", "c", "A", "B", "Z", "0", "1", " ", " ", "-", "_", ".", ",", "&", "<", ">", "\"", "'", "/", "%", "#", "\n", "\t"];
const WIDE = ["a", "B", " ", "é", "É", "e\u0301", "ß", "İ", "中", "😀", "👨‍👩‍👧", "🇮🇳", "\u0301", "\r\n", "Σ", "ﬁ", "\u00a0"];
const make = (alpha, max = 12) => () => times(r.int(max), () => pick(alpha)).join("");
const ascii = make(ASCII), wide = make(WIDE, 8), mixed = () => (r.int(2) ? ascii() : wide());
const WORDS = ["foo", "bar", "baz", "qux", "ab", "zed"];
const words = (min = 1) => times(min + r.int(4), () => pick(WORDS));
const cap = (w) => w[0].toUpperCase() + w.slice(1);
const set = () => times(r.int(4), () => pick(ASCII)).join("");
const sub = (s) => (s.length && r.int(3) ? s.slice(r.int(s.length)).slice(0, 1 + r.int(3)) : pick(["a", "ab", "aa", " ", "-", "zz"]));
const nonEmptySub = (s) => sub(s) || "a";
const positions = (s, x) => { const out = []; for (let i = s.indexOf(x); i >= 0; i = s.indexOf(x, i + 1)) out.push(i); return out; };
const cps = (s) => Array.from(s, (c) => c.codePointAt(0));
const cmp = (a, b) => { for (let i = 0; i < a.length && i < b.length; i++) if (a[i] !== b[i]) return Math.sign(a[i] - b[i]); return Math.sign(a.length - b.length); };
const lowerAscii = (s) => s.replace(/[A-Z]/g, (c) => c.toLowerCase());
const trimSet = (s, chars) => { let a = 0, b = s.length; while (a < b && chars.includes(s[a])) a++; while (b > a && chars.includes(s[b - 1])) b--; return s.slice(a, b); };
const caesar = (s, n = 0) => s.replace(/[A-Za-z]/g, (c) => { const base = c <= "Z" ? 65 : 97; return String.fromCharCode(base + ((((c.charCodeAt(0) - base + n) % 26) + 26) % 26)); });
const ESC = { "&": "&amp;", "<": "&lt;", ">": "&gt;", "\"": "&quot;", "'": "&#39;" };
// a lone combining mark would join its neighbour, so it is not offered as a cluster of its own
const CLUSTERS = WIDE.filter((c) => c !== "\u0301"), built = new Map([["", []]]);
const fromClusters = () => { const parts = times(r.int(8), () => pick(CLUSTERS)); built.set(parts.join(""), parts); return parts.join(""); };

const M = {};
const add = (name, recv, args, ref) => (M[name] = [recv, args, ref]);
const none = () => [];
add("isEmpty", () => pick(["", mixed()]), none, (s) => s === "");
add("trimPrefix", ascii, (s) => [r.int(2) ? s.slice(0, r.int(4)) : sub(s)], (s, p) => (s.startsWith(p) ? s.slice(p.length) : s));
add("trimSuffix", ascii, (s) => [r.int(2) ? s.slice(s.length - r.int(4)) : sub(s)], (s, p) => (p && s.endsWith(p) ? s.slice(0, -p.length) : s));
add("trimChars", ascii, () => [set()], trimSet);
add("containsAny", ascii, () => [set()], (s, c) => [...c].some((x) => s.includes(x)));
add("indexOfAny", ascii, () => [set()], (s, c) => { const i = [...s].findIndex((x) => c.includes(x)); return i; });
add("indexOfAll", make(["a", "b", "a"], 16), (s) => [nonEmptySub(s)], positions);
add("count", ascii, () => [pick(ASCII)], (s, x) => positions(s, x).length);
add("equalsIgnoreCase", make(["a", "A", "z", "Z", "é", "É", "1", "@", "`"], 4), (s) => [r.int(2) ? [...s].map((c) => (r.int(2) ? c.toUpperCase() : c.toLowerCase())).join("") : make(["a", "A", "é", "@", "`"], 4)()], (a, b) => lowerAscii(a) === lowerAscii(b));
add("localeCompare", mixed, (s) => [r.int(3) ? mixed() : s.normalize(pick(["NFC", "NFD"]))], (a, b) => cmp(cps(a.normalize("NFC")), cps(b.normalize("NFC"))));
// only the sign of localeCompare is meaningful

add("compareBytes", mixed, () => [mixed()], (a, b) => Math.sign(Buffer.compare(Buffer.from(a), Buffer.from(b))));
add("splitN", ascii, (s) => { const sep = nonEmptySub(s); return [sep, s.split(sep).length + r.int(3)]; }, (s, sep) => s.split(sep));
add("isBlank", () => (r.int(2) ? make([" ", "\t", "\n", "\r"], 5)() : ascii()), none, (s) => /^\s*$/.test(s));
add("first", ascii, () => [r.int(15)], (s, n) => s.slice(0, n));
add("last", ascii, () => [r.int(15)], (s, n) => (n ? s.slice(-n) : ""));
add("from", ascii, (s) => { const a = r.int(s.length + 1); return pick([[a], [a, a + r.int(s.length - a + 1)]]); }, (s, a, b) => s.slice(a, b));
add("to", ascii, (s) => [r.int(s.length + 1)], (s, b) => s.slice(0, b));
add("chars", mixed, none, (s) => Array.from(s));
add("codes", mixed, none, (s) => [...Buffer.from(s)]);
add("reverse", ascii, none, (s) => [...s].reverse().join(""));
add("insert", ascii, (s) => pick([["XY"], ["XY", r.int(s.length + 1)]]), (s, t, i = s.length) => s.slice(0, i) + t + s.slice(i));
add("remove", ascii, (s) => [nonEmptySub(s)], (s, x) => s.replace(x, () => ""));
add("removeAll", ascii, (s) => [nonEmptySub(s)], (s, x) => s.split(x).join(""));
add("compact", make([" ", " ", "\t", "\n", "a", "b"], 16), none, (s) => s.trim().replace(/\s+/g, " "));
add("shift", ascii, () => pick([[], [r.int(100) - 50]]), caesar);
add("pad", ascii, (s) => { const len = s.length + 2 * r.int(6), p = pick([undefined, "*", "ab"]); return p === undefined ? [len] : [len, p]; },
    (s, len, p = " ") => { const side = Math.max(0, (len - s.length) / 2), fill = p.repeat(side).slice(0, side); return fill + s + fill; });
add("capitalize", () => words().join(" "), () => pick([[], [false], [true], [false, true], [true, true]]), (s, lower, all) => { const one = (w) => (w ? w[0].toUpperCase() + (lower ? w.slice(1).toLowerCase() : w.slice(1)) : w); return all ? s.split(" ").map(one).join(" ") : one(s); });
add("underscore", () => words().map((w, i) => (i ? cap(w) : w)).join(""), none, (s) => s.replace(/[A-Z]/g, (c) => "_" + c.toLowerCase()));
add("dasherize", () => words().map((w, i) => (i ? cap(w) : w)).join(""), none, (s) => s.replace(/[A-Z]/g, (c) => "-" + c.toLowerCase()));
add("spacify", () => words().join(pick(["_", "-"])), none, (s) => s.replace(/[_-]/g, " "));
add("camelize", () => words().join(pick(["_", "-"])), () => pick([[], [true], [false]]), (s, upper = true) => s.split(/[_-]/).map((w, i) => (i || upper ? cap(w) : w)).join(""));
add("escapeHTML", ascii, none, (s) => s.replace(/[&<>"']/g, (c) => ESC[c]));
add("encodeBase64", () => mixed(), none, (s) => Buffer.from(s).toString("base64"));
add("decodeBase64", () => Buffer.from(mixed()).toString("base64"), none, (s) => Buffer.from(s, "base64").toString());
add("escapeURL", mixed, () => pick([[], [true], [false]]), (s, p) => (p ? encodeURIComponent(s) : encodeURI(s)));
add("unescapeURL", () => (r.int(2) ? encodeURI : encodeURIComponent)(mixed()), () => pick([[], [true], [false]]), (s, p) => (p ? decodeURI(s) : decodeURIComponent(s)));
add("stripAnsi", make(["a", "b", " ", "\x1b[0m", "\x1b[31m", "\x1b[1;38;5;200m", "\x1b[2K", "é", "[31m"], 8), none, (s) => s.replace(/\x1b\[[0-9;]*[A-Za-z]/g, ""));
add("graphemes", fromClusters, none, (s) => built.get(s));
add("toWellFormed", make(["a", "\ud800", "\udc00", "😀", "é"], 8), none, (s) => s.toWellFormed());
add("isWellFormed", make(["a", "\ud800", "\udc00", "😀", "é"], 8), none, (s) => s.isWellFormed());
add("lines", () => words().join(pick(["\n", "\n", "\r\n"])), none, (s) => s.split(/\r?\n/));
add("words", () => words().join(pick([" ", "  ", "\t", "\n"])), none, (s) => s.split(/\s+/));
add("toNumber", () => pick(["", "  ", "\t "]) + pick(["0", "12", "-7", "+3.5", "1e3", "-.25", "7.", "0x1A", "inf", "-inf", "nan", "abc", ""]) + pick(["", "", "zz", " "]), none,
    (s) => { const t = s.trimStart(), m = /^[+-]?(0x[0-9a-f]+|inf|nan|(\d+(\.\d*)?|\.\d+)(e[+-]?\d+)?)/i.exec(t); if (!m) return NaN; const sign = m[0][0] === "-" ? -1 : 1, body = m[1].toLowerCase(); return sign * (body === "inf" ? Infinity : body === "nan" ? NaN : Number(body)); });
M["toNumber base"] = [() => pick(["", " "]) + pick(["", "-"]) + pick(["0", "1", "10", "7f", "zz", "Z9", "102", "777"]) + pick(["", "!", " "]), () => [2 + r.int(35)], (s, b) => parseInt(s, b) + 0];
emit("string", M);

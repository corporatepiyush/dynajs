// Builds this folder's reference data in memory; importing the module is what builds it.
import { put, Buffer } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0x0521);
const pick = (a) => a[r.int(a.length)];
const SCHEMES = ["http:", "https:", "ws:", "wss:", "ftp:", "file:", "foo:", "sc:", "HTTP:", "", "a+b-c.d:", "1:", "mailto:", "blob:", "data:"];
const SLASH = ["//", "//", "//", "/", "", "\\\\", "/\\", "///"];
const HOSTS = ["example.com", "EXAMPLE.com", "a.b.c", "localhost", "127.0.0.1", "0x7f.1", "0300.0250.0.1", "192.168.0.257", "999999999999", "1.2.3.4.5", "[::1]", "[1:2:3:4:5:6:7:8]", "[::ffff:1.2.3.4]", "[1::]", "[::g]", "xn--nxasmq6b.com", "ma\u00f1ana.com", "\uff21.com", "a%2eb", "%41", "a b", "a<b", "", ".", "..", "a..b", "-", "09", "0.", "4294967295", "4294967296", "a\tb"];
const PORTS = ["", "", "", ":80", ":443", ":0", ":65535", ":65536", ":08080", ":x", ":", ":21"];
const SEG = ["a", "b", ".", "..", "%2e", "%2E.", "", " ", "c d", "\u00e9", "%", "%zz", "<>", "\"", "`", "{}", "|", "^", "C:", "C|", "'", ";", "=", "&", "#", "?", "@", ":", "\\", "\ud800", "\0", "\u4e2d", "\ud83d\ude00", "\t", "\n"];
const some = (sep, n) => Array.from({ length: r.int(n) }, () => pick(SEG) + (r.int(4) ? "" : pick(SEG))).join(sep);
const url = () => {
    let s = pick(["", "", "", " ", "\n", "\u0001"]) + pick(SCHEMES) + pick(SLASH);
    if (r.int(5) === 0) s += pick(SEG) + (r.int(2) ? ":" + pick(SEG) : "") + "@";
    s += pick(HOSTS) + pick(PORTS);
    if (r.int(4)) s += "/" + some("/", 5);
    if (r.int(3) === 0) s += "?" + some("&", 4);
    if (r.int(3) === 0) s += "#" + some("#", 3);
    return s;
};
const rel = () => pick(["", "a", "../b", "./c", "/d", "//h/p", "?q", "#f", "..", "g;x?y#z", "\\e", "C|/x", "file:x", "http:x", "%2e%2e/a"]) + (r.int(3) ? "" : some("/", 4));
const parses = [];
for (let i = 0; i < 9000; i++) {
    const relative = i % 3 === 0;
    parses.push([relative ? rel() : url(), relative ? url() : null]);
}
const VALUES = () => pick([pick(SCHEMES), pick(HOSTS), pick(HOSTS) + pick(PORTS), pick(PORTS).slice(1), "90x", "x90", "/a/../b", "?k=v", "#h", "", some("/", 4), pick(SEG), "user", "p@ss", "https", "file", "h\u00e9"]);
const SETTABLE = ["protocol", "username", "password", "host", "hostname", "port", "pathname", "search", "hash"];
const setters = Array.from({ length: 3000 }, () => [url(), Array.from({ length: 1 + r.int(5) }, () => [pick(SETTABLE), VALUES()])]);

const NAMES = ["a", "b", "A", "", " ", "&", "=", "+", "%", "\u00e9", "\u4e2d", "\ud83d\ude00", "\ud800", "~", "*", "-._", "#", "a b", "\uffff", "\ue000"];
const byBytes = (a, b) => Buffer.compare(Buffer.from(a.toWellFormed()), Buffer.from(b.toWellFormed()));
// application/x-www-form-urlencoded serialiser, from the URL standard
const formByte = (b) => (b === 0x20 ? "+" : /[*\-.0-9A-Z_a-z]/.test(String.fromCharCode(b)) ? String.fromCharCode(b) : "%" + b.toString(16).toUpperCase().padStart(2, "0"));
const formText = (x) => Array.from(new TextEncoder().encode(x), formByte).join("");
const params = [];
for (let i = 0; i < 1500; i++) {
    const init = Array.from({ length: r.int(6) }, () => [pick(NAMES), pick(NAMES)]);
    // names and values are scalar-value strings: a lone surrogate becomes U+FFFD on the way in
    let list = init.map(([k, v]) => [k.toWellFormed(), v.toWellFormed()]);
    const ops = [];
    for (let n = r.int(10); n > 0; n--) {
        const op = pick(["append", "delete", "deleteValue", "set", "get", "getAll", "has", "hasValue", "sort"]), k = pick(NAMES), v = pick(NAMES);
        const K = k.toWellFormed(), V = v.toWellFormed(), of = list.filter((e) => e[0] === K);
        let out = null;
        if (op === "append") list.push([K, V]);
        else if (op === "delete") list = list.filter((e) => e[0] !== K);
        else if (op === "deleteValue") list = list.filter((e) => e[0] !== K || e[1] !== V);
        else if (op === "set") { if (of.length) { of[0][1] = V; list = list.filter((e) => e[0] !== K || e === of[0]); } else list.push([K, V]); }
        else if (op === "get") out = of.length ? of[0][1] : null;
        else if (op === "getAll") out = of.map((e) => e[1]);
        else if (op === "has") out = of.length > 0;
        else if (op === "hasValue") out = of.some((e) => e[1] === V);
        else list = [...list].sort((x, y) => byBytes(x[0], y[0]));
        ops.push([op, k, v, out]);
    }
    params.push({ init, ops, str: list.map(([k, v]) => formText(k) + "=" + formText(v)).join("&"), list });
}
// WHATWG application/x-www-form-urlencoded parsing, written out: node's own parser mangles non-ASCII next to a bad escape
const percentDecode = (s) => {
    const b = Buffer.from(s.replace(/\+/g, " "), "utf8"), out = [];
    for (let k = 0; k < b.length; k++) {
        const hex = b[k] === 37 ? b.toString("latin1", k + 1, k + 3) : "";
        if (/^[0-9a-fA-F]{2}$/.test(hex)) { out.push(parseInt(hex, 16)); k += 2; } else out.push(b[k]);
    }
    return new TextDecoder("utf-8", { ignoreBOM: true }).decode(new Uint8Array(out));
};
const formParse = (s) => s.split("&").filter((x) => x !== "").map((x) => { const at = x.indexOf("="); return [percentDecode(at < 0 ? x : x.slice(0, at)), percentDecode(at < 0 ? "" : x.slice(at + 1))]; });
const texts = [];
for (let i = 0; i < 2500; i++) {
    const s = Array.from({ length: r.int(14) }, () => pick(["a", "=", "&", "+", "%", "%2", "%41", "%e2%82%ac", "%ff", "%c0%af", "%ed%a0%80", "\u00e9", "\ud800", " ", "?", "#", ";"])).join("");
    const list = formParse(s.startsWith("?") ? s.slice(1) : s);
    const last = {};
    for (const [k, v] of list) Object.defineProperty(last, k, { value: v, enumerable: true, writable: true, configurable: true });
    texts.push([s, formParse(s.startsWith("?") ? s.slice(1) : s), Object.entries(last)]);
}
function punyEncode(text) {
    const cps = Array.from(text, (c) => c.codePointAt(0)), out = cps.filter((c) => c < 128).map((c) => String.fromCharCode(c));
    const digit = (d) => "abcdefghijklmnopqrstuvwxyz0123456789"[d];
    let n = 128, delta = 0, bias = 72, h = out.length;
    const basic = h;
    if (basic) out.push("-");
    while (h < cps.length) {
        const m = Math.min(...cps.filter((c) => c >= n));
        delta += (m - n) * (h + 1);
        n = m;
        for (const c of cps) {
            if (c < n) delta++;
            if (c !== n) continue;
            let q = delta;
            for (let k = 36; ; k += 36) {
                const t = k <= bias ? 1 : k >= bias + 26 ? 26 : k - bias;
                if (q < t) break;
                out.push(digit(t + ((q - t) % (36 - t))));
                q = Math.floor((q - t) / (36 - t));
            }
            out.push(digit(q));
            delta = h === basic ? Math.floor(delta / 700) : delta >> 1;
            delta += Math.floor(delta / (h + 1));
            let k = 0;
            while (delta > 455) { delta = Math.floor(delta / 35); k += 36; }
            bias = k + Math.floor((36 * delta) / (delta + 38));
            delta = 0;
            h++;
        }
        delta++;
        n++;
    }
    return out.join("");
}
if (punyEncode("b\u00fccher") !== "bcher-kva") throw new Error("reference punycode is wrong");
const puny = [];
for (let i = 0; i < 2000; i++) {
    const s = Array.from({ length: r.int(i % 40 === 0 ? 100 : 20) }, () => String.fromCodePoint(pick([0x2d, 0x61 + r.int(26), 0x30 + r.int(10), 0xe0 + r.int(30), 0x4e00 + r.int(200), 0x1f600 + r.int(40), 0x3b1 + r.int(20), 0x10ffff]))).join("");
    puny.push([s, punyEncode(s)]);
}
put("url/url", ({ parses, setters, params, texts, puny }));

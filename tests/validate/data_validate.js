// Builds this folder's reference data in memory; importing the module is what builds it.
import { put as hold, Buffer } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0x7a11);
const pick = (a) => a[r.int(a.length)];
const many = (n, f) => Array.from({ length: n }, f);
const str = (alphabet, n) => many(n, () => alphabet[r.int(alphabet.length)]).join("");
const LOWER = "abcdefghijklmnopqrstuvwxyz", UPPER = LOWER.toUpperCase(), DIGIT = "0123456789", ALPHA = LOWER + UPPER, ALNUM = ALPHA + DIGIT;
const HEX = DIGIT + "abcdefABCDEF", PUNCT = "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~";
const cases = {};
// the empty byte string is left out of the base64 predicates: the contract does not say whether it counts
const put = (fn, s, ok) => { if (s !== "" || !fn.startsWith("isBase64")) (cases[fn] ??= []).push([s, ok ? 1 : 0]); };
/** Replaces one character with one drawn from `bad`, at a random position. */
const poison = (s, bad) => { const i = r.int(s.length); return s.slice(0, i) + pick([...bad]) + s.slice(i + 1); };
const NONASCII = ["é", "ß", "中", "Ω", "ａ", "１", "\u0080", "\0", " ", "\n"];

const octet = () => String(pick([0, 1, 9, 10, 99, 100, 127, 199, 200, 249, 250, 255, r.int(256)]));
const v4 = () => many(4, octet).join(".");
const group = () => str(HEX, 1 + r.int(4));
function v6() {
    const tail = r.int(4) === 0 ? [v4()] : [];
    const n = tail.length ? 6 : 8;
    const g = many(n, group);
    if (r.int(2)) return [...g, ...tail].join(":");
    const at = r.int(n + 1), cut = 1 + r.int(Math.min(4, n - at + 1));
    const head = g.slice(0, at), rest = [...g.slice(Math.min(n, at + cut)), ...tail];
    if (head.length + rest.length - tail.length >= n) return [...g, ...tail].join(":");
    return head.join(":") + "::" + rest.join(":");
}
function luhnDigit(body) {
    let s = 0;
    for (let i = 0; i < body.length; i++) { let d = +body[body.length - 1 - i]; if (i % 2 === 0) { d *= 2; if (d > 9) d -= 9; } s += d; }
    return (10 - (s % 10)) % 10;
}
const IBAN_LEN = { AD: 24, AT: 20, BE: 16, CH: 21, CZ: 24, DE: 22, DK: 18, ES: 24, FI: 18, FR: 27, GB: 22, GR: 27, IE: 22, IT: 27, LU: 20, NL: 18, NO: 15, PL: 28, PT: 25, SE: 24 };
function mod97(s) { let m = 0; for (const c of s) { const v = parseInt(c, 36); m = (m * (v > 9 ? 100 : 10) + v) % 97; } return m; }
const pad = (n, w = 2) => String(n).padStart(w, "0");
const leap = (y) => y % 4 === 0 && (y % 100 !== 0 || y % 400 === 0);
const dim = (y, m) => [31, leap(y) ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31][m - 1];

for (let i = 0; i < 500; i++) {
    const n = 1 + r.int(i % 50 === 0 ? 2000 : 30);
    const al = str(ALPHA, n), an = str(ALNUM, n), as = many(n, () => String.fromCharCode(r.int(128))).join("");
    put("isAlpha", al, true); put("isAlpha", poison(al, [...DIGIT, ...PUNCT, ...NONASCII]), false);
    put("isAlphanumeric", an, true); put("isAlphanumeric", poison(an, [...PUNCT, ...NONASCII]), false);
    put("isAscii", as, true); put("isAscii", poison(as, ["é", "\u0080", "ÿ", "中", "😀"]), false);

    const q = v4();
    put("isIPv4", q, true); put("isIP", q, true); put("isIPv6", q, false);
    const parts = q.split(".");
    const k = r.int(4);
    for (const bad of [String(256 + r.int(700)), "0" + parts[k], "", "+1", " 1", "1a", "0x1", "-1"]) {
        const p = [...parts]; p[k] = bad; put("isIPv4", p.join("."), false); put("isIP", p.join("."), false);
    }
    put("isIPv4", parts.slice(0, 3).join("."), false); put("isIPv4", q + "." + octet(), false); put("isIPv4", q + " ", false); put("isIPv4", q + ".", false);

    const s6 = v6();
    put("isIPv6", s6, true); put("isIP", s6, true); put("isIPv4", s6, false);
    for (const bad of [s6 + "%eth0", s6 + ":12345", "1::" + group() + "::2", poison(s6, ["g", "x", " ", "-"]), s6 + ":", ":" + s6.replace(/^::/, "1:"),
        many(9, group).join(":"), many(7, group).join(":")]) { put("isIPv6", bad, false); put("isIP", bad, false); }

    const port = r.int(65536);
    put("isPort", String(port), true);
    for (const bad of [String(65536 + r.int(100000)), "0" + port, "+" + port, "-" + port, " " + port, port + " ", port + ".0", "1e3", "", "0x10"]) put("isPort", bad, false);

    const hex = str(HEX, 2 * (1 + r.int(40)));
    put("isHex", hex, true); put("isHex", hex + "a", false); put("isHex", poison(hex, ["g", " ", "-", "é"]), false);
    const color = "#" + str(HEX, pick([3, 6, 8]));
    put("isHexColor", color, true); put("isHexColor", color.slice(1), false); put("isHexColor", "#" + str(HEX, pick([1, 2, 4, 5, 7, 9])), false); put("isHexColor", poison(color, ["g", " "]), false);

    const uuid = [8, 4, 4, 4, 12].map((w) => str(HEX, w)).join("-");
    put("isUUID", uuid, true);
    for (const bad of [uuid.replace("-", ""), uuid + "0", uuid.slice(1), "{" + uuid + "}", "urn:uuid:" + uuid, poison(uuid, ["g", " "]), uuid.replaceAll("-", "_")]) put("isUUID", bad, false);

    const slug = many(1 + r.int(5), () => str(LOWER + DIGIT, 1 + r.int(8))).join("-").slice(0, 64).replace(/-$/, "");
    put("isSlug", slug, true);
    for (const bad of ["-" + slug.slice(0, 62), slug.slice(0, 62) + "-", slug.slice(0, 10) + "--a", "A" + slug.slice(0, 60), "a_b", "a b", "", str(LOWER, 65 + r.int(20))]) put("isSlug", bad, false);

    const e164 = (r.int(2) ? "+" : "") + pick([..."123456789"]) + str(DIGIT, 7 + r.int(8));
    put("isE164", e164, true);
    for (const bad of ["+" + str("123456789", 7), "+1" + str(DIGIT, 15), e164 + " ", e164 + "a", "++" + e164.replace("+", ""), "+1 555 0100"]) put("isE164", bad, false);

    const num = (r.int(3) ? "" : pick(["+", "-"])) + pick([str(DIGIT, 1 + r.int(30)), str(DIGIT, 1 + r.int(9)) + "." + str(DIGIT, 1 + r.int(9))]);
    put("isNumeric", num, true);
    for (const bad of [num + "e5", num + ".1.", "--1", "1-", "", "+", ".", "1,5", " 1", "1 ", "0x1", "Infinity", "NaN"]) put("isNumeric", bad, false);

    const bytes = Buffer.from(many(r.int(40), () => r() & 255));
    put("isBase64", bytes.toString("base64"), true);
    put("isBase64Url", bytes.toString("base64url"), true);
    if (bytes.length % 3) {
        put("isBase64", bytes.toString("base64").replace(/=+$/, ""), false);
        put("isBase64Url", bytes.toString("base64url") + "=", false);
        const A = UPPER + LOWER + DIGIT + "+/", t = bytes.toString("base64"), at = t.indexOf("=") - 1;
        put("isBase64", t.slice(0, at) + A[A.indexOf(t[at]) | 1] + t.slice(at + 1), false);
        const U = UPPER + LOWER + DIGIT + "-_", u = bytes.toString("base64url");
        put("isBase64Url", u.slice(0, -1) + U[U.indexOf(u.at(-1)) | 1], false);
    }
    if (bytes.length) { put("isBase64", poison(bytes.toString("base64"), ["-", "_", " ", "!"]), false); put("isBase64Url", poison(bytes.toString("base64url"), ["+", "/", " ", "="]), false); }

    const y = pick([1, 4, 100, 400, 1900, 2000, 2024, 2100, 9999, 1000 + r.int(3000)]), m = 1 + r.int(12), d = pick([1, dim(y, m), 1 + r.int(dim(y, m))]);
    const date = `${pad(y, 4)}-${pad(m)}-${pad(d)}`;
    put("isDateString", date, true);
    for (const bad of [`${pad(y, 4)}-${pad(m)}-${pad(dim(y, m) + 1)}`, `${pad(y, 4)}-13-01`, `${pad(y, 4)}-00-01`, `${pad(y, 4)}-01-00`, `${y}/${pad(m)}/${pad(d)}`, date + " ", date + "T00:00:00Z", `${pad(y, 4)}-${m}-1`]) put("isDateString", bad, false);

    const time = `${pad(r.int(24))}:${pad(r.int(60))}:${pad(r.int(60))}` + (r.int(2) ? "." + str(DIGIT, 1 + r.int(9)) : "");
    const off = r.int(2) ? "Z" : pick(["+", "-"]) + pad(r.int(24)) + ":" + pad(r.int(60));
    const stamp = date + "T" + time + off;
    put("isRFC3339", stamp, true);
    for (const bad of [date + " " + time + off, date + "T" + time, date + "T24:00:00Z", date + "T23:60:00Z", date + "T23:59:61Z", date + "T23:59:59+24:00", date + "T23:59:59+0100", date, stamp + "x", date + "T1:00:00Z", date + "T00:00:00.Z"]) put("isRFC3339", bad, false);

    let body = str("123456789", 1) + str(DIGIT, 10 + r.int(8));
    const card = body + luhnDigit(body);
    put("isCreditCard", card, true);
    put("isCreditCard", body + ((luhnDigit(body) + 1 + r.int(9)) % 10), false);
    for (const n2 of [pick([8, 11]), pick([20, 25])]) { const b = str(DIGIT, n2 - 1); put("isCreditCard", b + luhnDigit(b), false); }

    const cc = pick(Object.keys(IBAN_LEN));
    const bban = str(DIGIT, IBAN_LEN[cc] - 4);
    const check = pad(98 - mod97(bban + cc + "00"));
    const iban = cc + check + bban;
    put("isIBAN", iban, true);
    put("isIBAN", cc + pad((+check + 1) % 100) + bban, false);
    put("isIBAN", iban.slice(0, -1), false); put("isIBAN", iban + "0", false);

    const label = () => str(ALNUM, 1) + (r.int(2) ? str(ALNUM + "-", r.int(10)) + str(ALNUM, 1) : "");
    const domain = many(1 + r.int(3), label).join(".") + "." + str(LOWER, 2 + r.int(5));
    put("isDomain", domain, true);
    for (const bad of ["-" + domain, "a-." + domain, "a.." + domain, str(LOWER, 64) + ".com", many(5, () => str(LOWER, 62)).join("."), v4(), "a b.com", "a_b.com", ""]) put("isDomain", bad, false);

    const local = many(1 + r.int(3), () => str(ALNUM, 1 + r.int(8))).join(pick([".", "_", "-", "+"]));
    const email = local + "@" + domain;
    put("isEmail", email, true);
    for (const bad of [local, "@" + domain, local + "@", local + "@@" + domain, "\"" + local + "\"@" + domain, local + " @" + domain, email + " ", local + "(c)@" + domain]) put("isEmail", bad, false);

    const json = JSON.stringify(pick([1, -0.5e10, "x\u0000é", true, null, [1, [2, {}]], { a: { b: [] }, "": 1 }, many(5, () => r.int(100))]));
    put("isJSON", json, true);
    for (const bad of [json + "}", "{a:1}", "'x'", "[1,]", "{\"a\":1,}", "", "01", "1.", "+1", "NaN", "undefined", "\"\t\""]) put("isJSON", bad, false);

    const tok = () => str(LOWER, 1 + r.int(10)) + (r.int(3) ? "" : pick(["+xml", ".v2", "-x"]));
    const mime = tok() + "/" + tok() + (r.int(2) ? "; " + tok() + "=" + tok() : "");
    put("isMimeType", mime, true);
    for (const bad of [tok(), "/" + tok(), tok() + "/", tok() + "//" + tok(), tok() + " /" + tok(), tok() + "/" + tok() + ";x", "a/b/c", "a/é"]) put("isMimeType", bad, false);
}
hold("validate/validate", (cases));

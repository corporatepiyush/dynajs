// Shared pieces of the input grammars and the batched runner every parser suite uses.
import { batches } from "./inputs.js";
import * as sys from "dyna:sys";

// DYNA_TRACE=1 prints each input before the call, so a crash or hang names it
const TRACE = sys.getEnv("DYNA_TRACE") === "1";

const adapt = (s) => ({ u32: s.u32, int: s.int, pick: (a) => a[s.int(a.length)], bool: (p = 2) => s.int(p) === 0, times: (n, f) => Array.from({ length: n }, (_, i) => f(i)) });

export const NUM = (r) => r.pick([() => String(r.int(10)), () => String(r.u32()), () => "-" + r.int(1000), () => r.pick(["0", "-0", "01", "00", "1.", ".5", "1e400", "-1e-400", "9007199254740993", "9223372036854775807", "9223372036854775808",
    "-9223372036854775809", "18446744073709551616", "4294967296", "2147483648", "0x1F", "0o17", "0b10", "1_000", "+1", "Infinity", "-Infinity", "NaN", "1.5e+3", "1E-7"]), () => r.int(1000) + "." + r.int(1e6), () => "1" + "0".repeat(r.int(40))])();
export const WORD = (r) => r.pick(["a", "b", "key", "name", "__proto__", "constructor", "toString", "x-y", "a.b", "é", "中", "😀", "A1", "_", "true", "null", "1", "", " "]);
export const CHAR = (r) => r.pick([() => String.fromCharCode(32 + r.int(95)), () => r.pick(["\0", "\n", "\r", "\t", "\b", "\f", "\v", "\x1b", "\x7f", "\u0085", "\u00a0", "\u2028", "\u2029", "\ufeff", "\ud800", "\udc00", "😀", "é", "e\u0301", "\u202e", "İ", "ß"]),
    () => String.fromCharCode(r.int(0x10000)), () => String.fromCodePoint(0x10000 + r.int(0x100000))])();
export const TEXT = (r, max = 24) => r.times(r.int(max), () => CHAR(r)).join("");
export const join = (r, n, f, sep) => r.times(n, f).join(sep);
export const ws = (r) => r.pick(["", "", " ", "  ", "\t", "\n", " \n "]);
export const nest = (r, d, leaf, wraps) => (d <= 0 ? leaf() : r.pick(wraps)(() => nest(r, d - 1, leaf, wraps)));
export const depth = (r, limit) => (r.bool(200) ? r.pick([limit - 1, limit, limit + 1, limit * 4]) : r.int(5));
export const jsonLeaf = (r) => r.pick([NUM(r), "true", "false", "null", JSON.stringify(TEXT(r, 10)), JSON.stringify(WORD(r))]);
export const json = (r, d = 0) => (d > 3 || r.bool() ? jsonLeaf(r) : r.bool() ? "[" + join(r, r.int(5), () => ws(r) + json(r, d + 1), ",") + "]" : "{" + join(r, r.int(5), () => ws(r) + JSON.stringify(WORD(r)) + ":" + ws(r) + json(r, d + 1), ",") + "}");
export const deepJson = (r, lim) => { const n = depth(r, lim), o = r.pick(["[", "{\"a\":"]); return o.repeat(n) + jsonLeaf(r) + (o === "[" ? "]" : "}").repeat(n); };
export const rbytes = (r, n) => Uint8Array.from({ length: n }, () => r.u32() & 255);
export const enc = (s) => new TextEncoder().encode(s);
export const cat = (...p) => { const a = p.map((x) => (typeof x === "string" ? enc(x) : x instanceof Uint8Array ? x : Uint8Array.from(x))); const out = new Uint8Array(a.reduce((n, x) => n + x.length, 0)); let at = 0; for (const x of a) { out.set(x, at); at += x.length; } return out; };
export const u = (v, n) => { const out = []; for (let i = n - 1; i >= 0; i--) out.push(Number((BigInt(v) >> BigInt(8 * i)) & 255n)); return out; };
export const le = (v, n) => u(v, n).reverse();
export const len = (r) => r.pick([0, 1, 2, 3, 15, 16, 23, 24, 31, 32, 127, 128, 255, 256, 65535, 65536, 0x7fffffff, 0xffffffff]);
export const TOKENS = ["\0", "\"", "'", "\\", "[", "]", "{", "}", "(", ")", "<", ">", ":", ",", ";", "=", "-", "+", "*", "&", "|", "#", "%", "/", ".", "\n", "\r", "\t", " ", "0", "9", "e", "x", "\ud800", "\udc00", "\ufeff", "😀", "é", "../", "<!--", "]]>", "--", "%00", "1e999", "null"];
export function mutateText(r, s, other) {
    for (let n = 1 + r.int(4); n > 0; n--) {
        const at = r.int(s.length + 1), k = 1 + r.int(8);
        s = r.pick([() => s.slice(0, at), () => s.slice(at), () => s.slice(0, at) + s.slice(at + k), () => s.slice(0, at) + r.pick(TOKENS) + s.slice(at), () => s.slice(0, at) + CHAR(r) + s.slice(at + 1), () => s.slice(0, at) + s.slice(at, at + k).repeat(2 + r.int(6)) + s.slice(at + k),
            () => s.slice(0, at) + other.slice(r.int(other.length + 1)), () => s.replace(/\d+/, () => NUM(r)), () => (r.bool(20) ? s.slice(0, at) + (s.slice(at, at + k) || "a").repeat(r.pick([256, 4096, 4097])) : s + r.pick(TOKENS))])();
        if (s.length > 100000) s = s.slice(0, 100000);
    }
    return s;
}
export function mutateBytes(r, b, other) {
    let a = Uint8Array.from(b);
    for (let n = 1 + r.int(4); n > 0; n--) {
        const at = r.int(a.length + 1), k = 1 + r.int(8);
        a = r.pick([() => a.subarray(0, at), () => a.subarray(at), () => cat(a.subarray(0, at), a.subarray(at + k)), () => cat(a.subarray(0, at), rbytes(r, k), a.subarray(at)), () => { const c = Uint8Array.from(a); if (c.length) c[r.int(c.length)] ^= 1 << r.int(8); return c; },
            () => { const c = Uint8Array.from(a); if (c.length) c[r.int(c.length)] = r.pick([0, 1, 0x7f, 0x80, 0xfe, 0xff]); return c; }, () => cat(a.subarray(0, at), u(len(r), 4), a.subarray(at + 4)), () => cat(a.subarray(0, at), a.subarray(at, at + k), a.subarray(at)), () => cat(a.subarray(0, at), other.subarray(r.int(other.length + 1)))])();
    }
    return a;
}

// 3 in 10 valid, 5 in 10 damaged valid, 2 in 10 unstructured
function shape(kind, valid, r) {
    const made = valid(r), mode = r.int(10);
    if (mode < 3) return made;
    if (kind === "text") return mode < 8 ? mutateText(r, made, made) : mutateText(r, "", made);
    if (kind === "bytes") return mode < 8 ? mutateBytes(r, made, made) : rbytes(r, r.int(64));
    return made.map((x) => (r.bool(3) ? mutateText(r, x, x).replace(/\0/g, "") : x));
}

/** One test per parser: `count` inputs, built `size` at a time; each call must return or throw an Error. */
export function parserCase(t, name, kind, count, size, valid, call) {
    t.test(name + " returns or throws an Error on " + count + " inputs", async (a) => {
        let done = 0;
        for (const batch of batches(name, count, size, (s) => shape(kind, valid, adapt(s)))) {
            let bad = null;
            for (const v of batch) {
                if (TRACE) console.log("INPUT " + JSON.stringify(v instanceof Uint8Array ? v.toHex() : v));
                try {
                    const r = call(v);
                    if (r !== null && typeof r === "object" && typeof r.then === "function") await r;
                } catch (e) {
                    if (!(e instanceof Error)) bad ??= String(e) + " for " + String(v).slice(0, 200);
                }
            }
            a.ok(bad === null, "batch at " + done + ": threw a non-Error " + bad);
            done += batch.length;
        }
    });
}

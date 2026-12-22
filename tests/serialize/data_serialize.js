// Builds this folder's reference data in memory; importing the module is what builds it.
import { put, Buffer } from "../lib/memory.js";
import { rng, b64 } from "../lib/gen_corpus.mjs";

const r = rng(0x5e71);
const pick = (a) => a[r.int(a.length)];
const EDGES = [0, 1, 23, 24, 127, 128, 255, 256, 65535, 65536, 2 ** 31 - 1, 2 ** 31, 2 ** 32 - 1, 2 ** 32, 2 ** 53 - 1];
const ATOM = ["a", "Z", " ", "\0", "é", "中", "😀", "\"", "__", "x"];
const str = () => {
    const n = r.int(12) === 0 ? pick([31, 32, 255, 256, 23, 24, 700]) : r.int(10);
    return Array.from({ length: n }, () => (n > 20 ? "s" : pick(ATOM))).join("");
};
const int = () => {
    const v = r.int(3) === 0 ? r() * (r.int(2) ? 1 : 2 ** 16) : pick(EDGES) + pick([0, 0, -1, 1]);
    const n = Math.min(v, Number.MAX_SAFE_INTEGER);
    return r.int(2) ? -n : n;
};
const float = () => pick([0.5, -0.5, 1.5, 3.141592653589793, 1e300, -1e-300, 5e-324, 100000.25, r() / 997 + 0.125, -(r() / 7919) - 0.5]);
function value(depth) {
    const k = r.int(depth > 3 ? 6 : 9);
    if (k === 0) return null;
    if (k === 1) return r.int(2) === 1;
    if (k === 2 || k === 3) return int();
    if (k === 4) return float();
    if (k === 5) return str();
    const n = r.int(10) === 0 ? pick([15, 16, 23, 24, 40]) : r.int(5);
    if (k === 6 || k === 7) return Array.from({ length: n }, () => value(n > 8 ? 9 : depth + 1));
    return Object.fromEntries(Array.from({ length: n }, (_, i) => ["k" + i + str().slice(0, 5).toWellFormed(), value(n > 8 ? 9 : depth + 1)]));
}

const te = new TextEncoder();
const be = (v, n) => { const out = []; let x = BigInt(v); for (let i = 0; i < n; i++) { out.unshift(Number(x & 255n)); x >>= 8n; } return out; };
const f64 = (v) => { const b = Buffer.alloc(8); b.writeDoubleBE(v); return [...b]; };

function mp(v, out) {
    if (v === null) out.push(0xc0);
    else if (typeof v === "boolean") out.push(v ? 0xc3 : 0xc2);
    else if (typeof v === "number" && Number.isInteger(v) && !Object.is(v, -0) && Math.abs(v) <= Number.MAX_SAFE_INTEGER) {
        if (v >= 0) out.push(...(v < 128 ? [v] : v < 256 ? [0xcc, v] : v < 65536 ? [0xcd, ...be(v, 2)] : v < 2 ** 32 ? [0xce, ...be(v, 4)] : [0xcf, ...be(v, 8)]));
        else out.push(...(v >= -32 ? [v & 255] : v >= -128 ? [0xd0, v & 255] : v >= -32768 ? [0xd1, ...be(v & 0xffff, 2)]
            : v >= -(2 ** 31) ? [0xd2, ...be(v >>> 0, 4)] : [0xd3, ...be((1n << 64n) + BigInt(v), 8)]));
    } else if (typeof v === "number") out.push(0xcb, ...f64(v));
    else if (typeof v === "string") {
        const b = te.encode(v), n = b.length;
        out.push(...(n < 32 ? [0xa0 | n] : n < 256 ? [0xd9, n] : n < 65536 ? [0xda, ...be(n, 2)] : [0xdb, ...be(n, 4)]));
        // one push per byte: a spread of 70,000 arguments is past the engine call limit
        for (const x of b) out.push(x);
    } else if (Array.isArray(v)) {
        out.push(...(v.length < 16 ? [0x90 | v.length] : v.length < 65536 ? [0xdc, ...be(v.length, 2)] : [0xdd, ...be(v.length, 4)]));
        for (const x of v) mp(x, out);
    } else {
        const keys = Object.keys(v);
        out.push(...(keys.length < 16 ? [0x80 | keys.length] : [0xde, ...be(keys.length, 2)]));
        for (const k of keys) { mp(k, out); mp(v[k], out); }
    }
    return out;
}
const head = (major, n) => { const m = major << 5; return n < 24 ? [m | n] : n < 256 ? [m | 24, n] : n < 65536 ? [m | 25, ...be(n, 2)] : n < 2 ** 32 ? [m | 26, ...be(n, 4)] : [m | 27, ...be(n, 8)]; };
/** Canonical map order: encoded key bytes compared byte-wise. */
function cbor(v, out, sorted) {
    if (v === null) out.push(0xf6);
    else if (typeof v === "boolean") out.push(v ? 0xf5 : 0xf4);
    else if (typeof v === "number" && Number.isInteger(v) && !Object.is(v, -0) && Math.abs(v) <= Number.MAX_SAFE_INTEGER) out.push(...(v >= 0 ? head(0, v) : head(1, -1 - v)));
    else if (typeof v === "number") out.push(0xfb, ...f64(v));
    else if (typeof v === "string") { const b = te.encode(v); out.push(...head(3, b.length)); for (const x of b) out.push(x); }
    else if (Array.isArray(v)) { out.push(...head(4, v.length)); for (const x of v) cbor(x, out, sorted); }
    else {
        const keys = Object.keys(v);
        if (sorted) keys.sort((a, b) => Buffer.compare(Buffer.from(cbor(a, [], true)), Buffer.from(cbor(b, [], true))));
        out.push(...head(5, keys.length));
        for (const k of keys) { cbor(k, out, sorted); cbor(v[k], out, sorted); }
    }
    return out;
}
const values = [...EDGES.flatMap((e) => [e, -e, -e - 1]).filter((n) => Number.isSafeInteger(n)).map((n) => n + 0),
    "", "x".repeat(31), "x".repeat(32), "x".repeat(65536), [], {}, Array(65536).fill(1)];
while (values.length < 1800) values.push(value(0));
// shortest-float encodings are an encoder choice, so CBOR floats are compared only through decoding
const hasFloat = (v) => (typeof v === "number" ? !Number.isSafeInteger(v) : v && typeof v === "object" ? Object.values(v).some(hasFloat) : false);
const cases = values.map((x) => JSON.parse(JSON.stringify(x))).map((v) => ({ v, mp: b64(mp(v, [])), cbor: b64(cbor(v, [], false)), canon: b64(cbor(v, [], true)), float: hasFloat(v) ? 1 : 0 }));
put("serialize/serialize", ({ cases }));

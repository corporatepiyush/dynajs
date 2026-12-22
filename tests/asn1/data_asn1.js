// Builds this folder's reference data in memory; importing the module is what builds it.
import { put, Buffer } from "../lib/memory.js";
import { rng, b64 } from "../lib/gen_corpus.mjs";

const r = rng(0x0690);
const pick = (a) => a[r.int(a.length)];
const bytes = (n) => Buffer.from(Array.from({ length: n }, () => r() & 255));
const length = (n) => { if (n < 128) return Buffer.from([n]); const h = []; for (let v = n; v; v = Math.floor(v / 256)) h.unshift(v % 256); return Buffer.from([128 | h.length, ...h]); };
const identifier = (cls, constructed, tag) => {
    const first = (cls << 6) | (constructed ? 32 : 0);
    if (tag < 31) return Buffer.from([first | tag]);
    const t = [tag & 127];
    for (let v = Math.floor(tag / 128); v; v = Math.floor(v / 128)) t.unshift(128 | (v & 127));
    return Buffer.from([first | 31, ...t]);
};
const tlv = (cls, constructed, tag, body) => Buffer.concat([identifier(cls, constructed, tag), length(body.length), body]);
const integer = (v) => { let n = 1; while (v < -(1n << BigInt(8 * n - 1)) || v >= 1n << BigInt(8 * n - 1)) n++; let u = BigInt.asUintN(8 * n, v); const out = []; for (let k = 0; k < n; k++) { out.unshift(Number(u & 255n)); u >>= 8n; } return Buffer.from(out); };
const base128 = (v) => { const out = [Number(v & 127n)]; for (v >>= 7n; v; v >>= 7n) out.unshift(128 | Number(v & 127n)); return out; };
const oid = (arcs) => Buffer.from([...base128(arcs[0] * 40n + arcs[1]), ...arcs.slice(2).flatMap(base128)]);
const str = (cps) => Array.from({ length: r.int(i % 60 === 0 ? 200 : 16) }, () => pick(cps)).join("");
const ANY = ["a", "Z", "0", " ", "é", "中", "😀", "\0"], BMP = ["a", "é", "中", "Ω", " "], ASCII = ["a", "Z", "0", " ", "@", "."], PRINT = ["a", "Z", "0", " ", "'", "(", ")", "+", ",", "-", ".", "/", ":", "=", "?"];
const ucs = (s, w) => Buffer.concat([...s].map((c) => { const b = Buffer.alloc(w); b.writeUIntBE(c.codePointAt(0), 0, w); return b; }));
let i = 0;
function node(depth) {
    const k = r.int(depth > 3 ? 13 : 16);
    const leaf = (build, args, tag, value, body) => ({ d: [build, ...args], want: { cls: 0, tag, value }, der: tlv(0, false, tag, body) });
    if (k === 0) { let v = BigInt.asIntN(pick([8, 16, 32, 53, 54, 64, 128, 256]), BigInt("0x" + bytes(32).toString("hex"))); if (r.int(6) === 0) v = pick([0n, 127n, 128n, -128n, -129n, 9007199254740992n, -9007199254740992n]); return leaf("int", [{ big: String(v) }], 2, { big: String(v) }, integer(v)); }
    if (k === 1) { const v = r.int(2) === 1; return leaf("bool", [v], 1, v, Buffer.from([v ? 255 : 0])); }
    if (k === 2) return leaf("null", [], 5, null, Buffer.alloc(0));
    if (k === 3) { const b = bytes(r.int(i % 40 === 0 ? 70000 : 40)); return leaf("octets", [{ b64: b64(b) }], 4, { b64: b64(b) }, b); }
    if (k === 4) { const b = bytes(r.int(12)), unused = b.length ? r.int(8) : 0; if (b.length) b[b.length - 1] &= 255 << unused; return leaf("bitString", [{ b64: b64(b) }, unused], 3, { unused, b64: b64(b) }, Buffer.concat([Buffer.from([unused]), b])); }
    if (k === 5) { const a0 = BigInt(r.int(3)), a1 = BigInt(r.int(a0 === 2n ? 200 : 40)); const arcs = [a0, a1, ...Array.from({ length: r.int(8) }, () => BigInt(pick([0, 1, 127, 128, 16383, 16384, 113549, r()])))]; const s = arcs.join("."); return leaf("oid", [s], 6, s, oid(arcs)); }
    if (k === 6) { const s = str(ANY); return leaf("utf8", [s], 12, s, Buffer.from(s)); }
    if (k === 7) { const s = str(ASCII); return leaf("ia5String", [s], 22, s, Buffer.from(s)); }
    if (k === 8) { const s = str(PRINT); return leaf("printable", [s], 19, s, Buffer.from(s)); }
    if (k === 9) { const s = str(BMP); return leaf("bmpString", [s], 30, s, ucs(s, 2)); }
    if (k === 10) { const s = str(ANY); return leaf("universalString", [s], 28, s, ucs(s, 4)); }
    if (k === 11) return leaf("utcTime", ["260501120000Z"], 23, "260501120000Z", Buffer.from("260501120000Z"));
    if (k === 12) { const tag = pick([0, 1, 30, 31, 127, 128, 16384]), b = bytes(r.int(20)); return { d: ["context", tag, { b64: b64(b) }], want: { cls: 2, tag, value: { b64: b64(b) } }, der: tlv(2, false, tag, b) }; }
    const kids = Array.from({ length: r.int(6) }, () => node(depth + 1));
    const body = Buffer.concat(kids.map((x) => x.der));
    if (k === 13) { const tag = pick([0, 3, 31, 200]); return { d: ["contextC", tag, { kids: kids.map((x) => x.d) }], want: { cls: 2, tag, value: { b64: b64(body) } }, der: tlv(2, true, tag, body) }; }
    return { d: ["seq", { kids: kids.map((x) => x.d) }], want: { cls: 0, tag: 16, value: kids.map((x) => x.want) }, der: tlv(0, true, 16, body) };
}
const cases = [];
for (i = 0; i < 2000; i++) { const n = node(0); cases.push({ d: n.d, want: n.want, der: b64(n.der) }); }
put("asn1/asn1", ({ cases }));

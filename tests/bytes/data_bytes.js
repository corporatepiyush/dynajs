// Builds this folder's reference data in memory; importing the module is what builds it.
import { put, Buffer } from "../lib/memory.js";
import { rng, b64 } from "../lib/gen_corpus.mjs";

const r = rng(0xb17e5);
const pick = (a) => a[r.int(a.length)];
const search = [];
for (let i = 0; i < 2500; i++) {
    const alpha = pick([[97, 98], [0, 1, 255], [97, 98, 99, 100], Array.from({ length: 256 }, (_, k) => k)]);
    const n = r.int(i % 23 === 0 ? 3000 : 80);
    const hay = Buffer.from(Array.from({ length: n }, () => pick(alpha)));
    const m = i % 9 === 0 ? 0 : 1 + r.int(i % 17 === 0 ? 70 : 4);
    let needle = Buffer.from(Array.from({ length: m }, () => pick(alpha)));
    if (i % 2 && m <= n) needle = Buffer.from(hay.subarray(r.int(n - m + 1)).subarray(0, m));
    const from = r.int(n + 3);
    const at = [];
    for (let p = 0; p + needle.length <= n; p++) if (hay.subarray(p, p + needle.length).equals(needle)) at.push(p);
    const firstFrom = needle.length === 0 ? Math.min(from, n) : at.find((p) => p >= from) ?? -1;
    const lastFrom = needle.length === 0 ? Math.min(from, n) : at.filter((p) => p <= from).at(-1) ?? -1;
    // fromIndex is clamped to the length, so the empty needle still counts once past the end
    let count = 0;
    if (!needle.length) count = n - Math.min(from, n) + 1;
    else for (let p = from; ;) { const q = at.find((x) => x >= p); if (q === undefined) break; count++; p = q + needle.length; }
    const set = Buffer.from(Array.from({ length: r.int(5) }, () => pick(alpha)));
    let any = -1;
    for (let p = from; p < n; p++) if (set.includes(hay[p])) { any = p; break; }
    search.push({ h: b64(hay), n: b64(needle), from, first: firstFrom, last: lastFrom, all0: at.length > 0 || !needle.length ? 1 : 0, count, set: b64(set), any,
        starts: from <= n && at.includes(from) || (!needle.length && from <= n) ? 1 : 0, cmp: Buffer.compare(hay, needle) });
}

const CP = () => pick([0, 0x41, 0x7f, 0x80, 0xff, 0x100, 0x7ff, 0x800, 0xd7ff, 0xe000, 0xfffd, 0xffff, 0x10000, 0x10ffff, r.int(0x80), r.int(0x800), r.int(0xd800), 0x10000 + r.int(0x100000)]);
const text = [];
for (let i = 0; i < 1500; i++) {
    const latin = i % 3 === 0;
    const s = String.fromCodePoint(...Array.from({ length: r.int(i % 31 === 0 ? 600 : 24) }, () => (latin ? r.int(256) : CP())));
    text.push({ s, u8: b64(Buffer.from(s, "utf8")), u16: b64(Buffer.from(s, "utf16le")), cps: [...s].length, latin: latin ? b64(Buffer.from(s, "latin1")) : null });
}
const validity = [];
const strict = new TextDecoder("utf-8", { fatal: true });
const ok = (u) => { try { strict.decode(u); return 1; } catch { return 0; } };
const BYTES = [0x00, 0x41, 0x7f, 0x80, 0x8f, 0x90, 0x9f, 0xa0, 0xbf, 0xc0, 0xc1, 0xc2, 0xdf, 0xe0, 0xe1, 0xed, 0xee, 0xef, 0xf0, 0xf1, 0xf4, 0xf5, 0xfe, 0xff];
for (let i = 0; i < 6000; i++) {
    let u = Buffer.from(Array.from({ length: 1 + r.int(8) }, () => pick(BYTES)));
    if (i % 4 === 0) u = Buffer.concat([Buffer.alloc(r.int(70), 97), u, Buffer.alloc(r.int(70), 98)]);
    validity.push([b64(u), ok(u)]);
}
put("bytes/bytes", ({ search, text, validity }));

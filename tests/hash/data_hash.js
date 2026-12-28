// Builds this folder's reference data in memory; importing the module is what builds it.
import { sanScale } from "../lib/parametric.js";
import { put } from "../lib/memory.js";
import { createHash, crc32, adler32 } from "../lib/digests.js";
import { corpus, b64, rng } from "../lib/gen_corpus.mjs";

const M64 = (1n << 64n) - 1n;
const rotl64 = (x, n) => ((x << BigInt(n)) | (x >> BigInt(64 - n))) & M64;
const le = (u, i, n) => { let v = 0n; for (let k = n - 1; k >= 0; k--) v = (v << 8n) | BigInt(u[i + k]); return v; };
const hex = (u) => new Uint8Array(u).toHex();
const crc32c = (u) => crc32(u, 0x82f63b78);

function keccakF(A) {
    let lfsr = 1;
    for (let round = 0; round < 24; round++) {
        const C = [0, 1, 2, 3, 4].map((x) => A[x] ^ A[x + 5] ^ A[x + 10] ^ A[x + 15] ^ A[x + 20]);
        for (let x = 0; x < 5; x++) {
            const d = C[(x + 4) % 5] ^ rotl64(C[(x + 1) % 5], 1);
            for (let y = 0; y < 25; y += 5) A[x + y] ^= d;
        }
        let x = 1, y = 0, cur = A[1];
        for (let t = 0; t < 24; t++) {
            [x, y] = [y, (2 * x + 3 * y) % 5];
            const next = A[x + 5 * y];
            A[x + 5 * y] = rotl64(cur, (((t + 1) * (t + 2)) / 2) % 64);
            cur = next;
        }
        for (let row = 0; row < 25; row += 5) {
            const t = A.slice(row, row + 5);
            for (let i = 0; i < 5; i++) A[row + i] = t[i] ^ (~t[(i + 1) % 5] & M64 & t[(i + 2) % 5]);
        }
        for (let j = 0; j < 7; j++) {
            if (lfsr & 1) A[0] ^= 1n << BigInt((1 << j) - 1);
            lfsr = lfsr & 0x80 ? ((lfsr << 1) ^ 0x71) & 0xff : lfsr << 1;
        }
    }
}
function sponge(u, rate, pad, outLen) {
    const A = new Array(25).fill(0n);
    const m = new Uint8Array((Math.floor(u.length / rate) + 1) * rate);
    m.set(u); m[u.length] ^= pad; m[m.length - 1] ^= 0x80;
    for (let o = 0; o < m.length; o += rate) { for (let i = 0; i < rate / 8; i++) A[i] ^= le(m, o + 8 * i, 8); keccakF(A); }
    const out = [];
    for (;;) {
        for (let i = 0; i < rate; i++) { out.push(Number((A[i >> 3] >> BigInt(8 * (i & 7))) & 255n)); if (out.length === outLen) return Uint8Array.from(out); }
        keccakF(A);
    }
}

const SIGMA = [[0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15],[14,10,4,8,9,15,13,6,1,12,0,2,11,7,5,3],[11,8,12,0,5,2,15,13,10,14,3,6,7,1,9,4],
    [7,9,3,1,13,12,11,14,2,6,5,10,4,0,15,8],[9,0,5,7,2,4,10,15,14,1,11,12,6,8,3,13],[2,12,6,10,0,11,8,3,4,13,7,5,15,14,1,9],
    [12,5,1,15,14,13,4,10,0,7,6,3,9,2,8,11],[13,11,7,14,12,1,3,9,5,0,15,4,8,6,2,10],[6,15,14,9,11,3,0,8,12,2,13,7,1,4,10,5],[10,2,8,4,7,6,1,5,15,11,9,14,3,12,13,0]];
function blake2(wide, u, outLen, key) {
    const W = wide ? 64 : 32, MASK = (1n << BigInt(W)) - 1n, BB = wide ? 128 : 64, R = wide ? 12 : 10;
    const [r1, r2, r3, r4] = wide ? [32, 24, 16, 63] : [16, 12, 8, 7];
    const rotr = (x, n) => ((x >> BigInt(n)) | (x << BigInt(W - n))) & MASK;
    const IV64 = ["6a09e667f3bcc908","bb67ae8584caa73b","3c6ef372fe94f82b","a54ff53a5f1d36f1","510e527fade682d1","9b05688c2b3e6c1f","1f83d9abfb41bd6b","5be0cd19137e2179"].map((s) => BigInt("0x" + s));
    const IV = wide ? IV64 : IV64.map((v) => v >> 32n);
    const h = IV.slice();
    h[0] ^= 0x01010000n ^ (BigInt(key.length) << 8n) ^ BigInt(outLen);
    const data = key.length ? (() => { const d = new Uint8Array(BB + u.length); d.set(key); d.set(u, BB); return d; })() : u;
    const blocks = Math.max(1, Math.ceil(data.length / BB));
    for (let b = 0; b < blocks; b++) {
        const block = new Uint8Array(BB); block.set(data.subarray(b * BB, (b + 1) * BB));
        const last = b === blocks - 1, t = BigInt(last ? data.length : (b + 1) * BB);
        const m = Array.from({ length: 16 }, (_, i) => le(block, i * (W / 8), W / 8));
        const v = [...h, ...IV];
        v[12] ^= t & MASK; v[13] ^= t >> BigInt(W); if (last) v[14] ^= MASK;
        const G = (a, b2, c, d, x, y) => {
            v[a] = (v[a] + v[b2] + x) & MASK; v[d] = rotr(v[d] ^ v[a], r1); v[c] = (v[c] + v[d]) & MASK; v[b2] = rotr(v[b2] ^ v[c], r2);
            v[a] = (v[a] + v[b2] + y) & MASK; v[d] = rotr(v[d] ^ v[a], r3); v[c] = (v[c] + v[d]) & MASK; v[b2] = rotr(v[b2] ^ v[c], r4);
        };
        for (let r = 0; r < R; r++) {
            const s = SIGMA[r % 10];
            G(0,4,8,12,m[s[0]],m[s[1]]); G(1,5,9,13,m[s[2]],m[s[3]]); G(2,6,10,14,m[s[4]],m[s[5]]); G(3,7,11,15,m[s[6]],m[s[7]]);
            G(0,5,10,15,m[s[8]],m[s[9]]); G(1,6,11,12,m[s[10]],m[s[11]]); G(2,7,8,13,m[s[12]],m[s[13]]); G(3,4,9,14,m[s[14]],m[s[15]]);
        }
        for (let i = 0; i < 8; i++) h[i] ^= v[i] ^ v[i + 8];
    }
    const out = new Uint8Array(outLen);
    for (let i = 0; i < outLen; i++) out[i] = Number((h[Math.floor(i / (W / 8))] >> BigInt(8 * (i % (W / 8)))) & 255n);
    return out;
}

const B3IV = [0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19];
const PERM = [2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8];
function b3compress(cv, block, counter, len, flags) {
    const v = [...cv, ...B3IV.slice(0, 4), counter >>> 0, Math.floor(counter / 2 ** 32) >>> 0, len, flags];
    let m = block.slice();
    const rotr = (x, n) => ((x >>> n) | (x << (32 - n))) >>> 0;
    const G = (a, b, c, d, x, y) => {
        v[a] = (v[a] + v[b] + x) >>> 0; v[d] = rotr(v[d] ^ v[a], 16); v[c] = (v[c] + v[d]) >>> 0; v[b] = rotr(v[b] ^ v[c], 12);
        v[a] = (v[a] + v[b] + y) >>> 0; v[d] = rotr(v[d] ^ v[a], 8); v[c] = (v[c] + v[d]) >>> 0; v[b] = rotr(v[b] ^ v[c], 7);
    };
    for (let r = 0; r < 7; r++) {
        G(0,4,8,12,m[0],m[1]); G(1,5,9,13,m[2],m[3]); G(2,6,10,14,m[4],m[5]); G(3,7,11,15,m[6],m[7]);
        G(0,5,10,15,m[8],m[9]); G(1,6,11,12,m[10],m[11]); G(2,7,8,13,m[12],m[13]); G(3,4,9,14,m[14],m[15]);
        m = PERM.map((i) => m[i]);
    }
    for (let i = 0; i < 8; i++) { v[i] = (v[i] ^ v[i + 8]) >>> 0; v[i + 8] = (v[i + 8] ^ cv[i]) >>> 0; }
    return v;
}
const words = (u) => { const b = new Uint8Array(64); b.set(u); const d = new DataView(b.buffer); return Array.from({ length: 16 }, (_, i) => d.getUint32(4 * i, true)); };
function blake3(u, outLen, key = B3IV, base = 0) {
    const chunk = (c, i) => {
        let cv = key;
        const n = Math.max(1, Math.ceil(c.length / 64));
        for (let b = 0; b < n - 1; b++) cv = b3compress(cv, words(c.subarray(b * 64, (b + 1) * 64)), i, 64, base | (b === 0 ? 1 : 0)).slice(0, 8);
        const tail = c.subarray((n - 1) * 64);
        return { cv, block: words(tail), counter: i, len: tail.length, flags: base | (n === 1 ? 1 : 0) | 2 };
    };
    const tree = (d, i) => {
        if (d.length <= 1024) return chunk(d, i);
        let left = 1024;
        while (left * 2 < d.length) left *= 2;
        const cv = (o) => b3compress(o.cv, o.block, o.counter, o.len, o.flags).slice(0, 8);
        const l = cv(tree(d.subarray(0, left), i)), r = cv(tree(d.subarray(left), i + left / 1024));
        return { cv: key, block: [...l, ...r], counter: 0, len: 64, flags: base | 4 };
    };
    const root = tree(u, 0), out = new Uint8Array(outLen);
    for (let ctr = 0; ctr * 64 < outLen; ctr++) {
        const w = b3compress(root.cv, root.block, ctr, root.len, root.flags | 8);
        for (let i = 0; i < 64 && ctr * 64 + i < outLen; i++) out[ctr * 64 + i] = (w[i >> 2] >>> (8 * (i & 3))) & 255;
    }
    return out;
}
const b3keyed = (u, n, key) => blake3(u, n, words(key).slice(0, 8), 16);
const b3derive = (u, ctx) => blake3(u, 32, words(blake3(new TextEncoder().encode(ctx), 32, B3IV, 32)).slice(0, 8), 64);

function xxh32(u, seed) {
    const P = [2654435761, 2246822519, 3266489917, 668265263, 374761393];
    const rotl = (x, n) => ((x << n) | (x >>> (32 - n))) >>> 0;
    const mul = (a, b) => Math.imul(a, b) >>> 0;
    const d = new DataView(u.buffer, u.byteOffset, u.length);
    const round = (a, i) => mul(rotl((a + mul(d.getUint32(i, true), P[1])) >>> 0, 13), P[0]);
    let i = 0, h;
    if (u.length >= 16) {
        const v = [(seed + P[0] + P[1]) >>> 0, (seed + P[1]) >>> 0, seed >>> 0, (seed - P[0]) >>> 0];
        for (; i + 16 <= u.length; i += 16) for (let k = 0; k < 4; k++) v[k] = round(v[k], i + 4 * k);
        h = (rotl(v[0], 1) + rotl(v[1], 7) + rotl(v[2], 12) + rotl(v[3], 18)) >>> 0;
    } else h = (seed + P[4]) >>> 0;
    h = (h + u.length) >>> 0;
    for (; i + 4 <= u.length; i += 4) h = mul(rotl((h + mul(d.getUint32(i, true), P[2])) >>> 0, 17), P[3]);
    for (; i < u.length; i++) h = mul(rotl((h + mul(u[i], P[4])) >>> 0, 11), P[0]);
    h = mul(h ^ (h >>> 15), P[1]); h = mul(h ^ (h >>> 13), P[2]);
    return (h ^ (h >>> 16)) >>> 0;
}
function xxh64(u, seed) {
    const P = [11400714785074694791n, 14029467366897019727n, 1609587929392839161n, 9650029242287828579n, 2870177450012600261n];
    const s = BigInt(seed), round = (a, l) => (rotl64((a + l * P[1]) & M64, 31) * P[0]) & M64;
    let i = 0, h;
    if (u.length >= 32) {
        const v = [(s + P[0] + P[1]) & M64, (s + P[1]) & M64, s, (s - P[0]) & M64];
        for (; i + 32 <= u.length; i += 32) for (let k = 0; k < 4; k++) v[k] = round(v[k], le(u, i + 8 * k, 8));
        h = (rotl64(v[0], 1) + rotl64(v[1], 7) + rotl64(v[2], 12) + rotl64(v[3], 18)) & M64;
        for (let k = 0; k < 4; k++) h = ((h ^ round(0n, v[k])) * P[0] + P[3]) & M64;
    } else h = (s + P[4]) & M64;
    h = (h + BigInt(u.length)) & M64;
    for (; i + 8 <= u.length; i += 8) h = (rotl64(h ^ round(0n, le(u, i, 8)), 27) * P[0] + P[3]) & M64;
    if (i + 4 <= u.length) { h = (rotl64(h ^ ((le(u, i, 4) * P[0]) & M64), 23) * P[1] + P[2]) & M64; i += 4; }
    for (; i < u.length; i++) h = (rotl64(h ^ ((BigInt(u[i]) * P[4]) & M64), 11) * P[0]) & M64;
    h = ((h ^ (h >> 33n)) * P[1]) & M64; h = ((h ^ (h >> 29n)) * P[2]) & M64;
    return (h ^ (h >> 32n)).toString(16).padStart(16, "0");
}
// published values the references must reproduce before anything is judged by them
const must = (got, want, what) => { if (got !== want) throw new Error("reference " + what + " is wrong: " + got); };
must(hex(sponge(new TextEncoder().encode("abc"), 136, 6, 32)), "3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532", "sha3-256");
must(hex(blake3(new Uint8Array(0), 32)), "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262", "blake3");
must(xxh32(new Uint8Array(0), 0), 0x02cc5d05, "xxh32");
must(xxh64(new Uint8Array(0), 0), "ef46db3751d8e999", "xxh64");
must(crc32c(new TextEncoder().encode("123456789")), 0xe3069283, "crc32c");
must(adler32(new TextEncoder().encode("Wikipedia")), 0x11e60398, "adler32");

// the reference digests are plain JS: under a sanitizer fewer inputs keep the suite inside its time limit
const inputs = corpus(0x5eed02, { dense: sanScale(290, 40), max: sanScale(8192, 1024), perShape: sanScale(6, 1), big: sanScale([65535, 65537], [4095, 4097]) });
const r = rng(5);
const rand = (n) => Uint8Array.from({ length: n }, () => r() & 255);
const cases = inputs.map((u, i) => {
    const n = (name) => (name.startsWith("sha3-") ? hex(sponge(u, { "sha3-224": 144, "sha3-256": 136, "sha3-384": 104, "sha3-512": 72 }[name], 6, Number(name.slice(5)) / 8)) : createHash(name).update(u).digest("hex"));
    const seed = i % 4 === 0 ? 0 : i % 4 === 1 ? 0xffffffff : r();
    const b2len = 1 + (i % 64), b2slen = 1 + (i % 32), xlen = 1 + r.int(400);
    const bkey = rand(i % 65), skey = rand(i % 33), k3 = rand(32), ctx = "dynajs test context " + i;
    return {
        in: b64(u),
        md5: n("md5"), sha1: n("sha1"), sha224: n("sha224"), sha256: n("sha256"), sha384: n("sha384"), sha512: n("sha512"),
        sha3_224: n("sha3-224"), sha3_256: n("sha3-256"), sha3_384: n("sha3-384"), sha3_512: n("sha3-512"),
        keccak256: hex(sponge(u, 136, 1, 32)),
        crc32: crc32(u) >>> 0, crc32c: crc32c(u), adler32: adler32(u),
        xlen, shake128: hex(sponge(u, 168, 0x1f, xlen)),
        shake256: hex(sponge(u, 136, 0x1f, xlen)),
        blake3: hex(blake3(u, xlen)),
        k3: b64(k3), blake3keyed: hex(b3keyed(u, 1 + (i % 100), k3)), ctx, blake3derive: hex(b3derive(u, ctx)),
        b2len, blake2b: hex(blake2(true, u, b2len, [])), bkey: b64(bkey), blake2bkeyed: hex(blake2(true, u, b2len, bkey)),
        b2slen, blake2s: hex(blake2(false, u, b2slen, [])), skey: b64(skey), blake2skeyed: hex(blake2(false, u, b2slen, skey)),
        seed, xxh32: xxh32(u, seed), xxh64: xxh64(u, seed),
    };
});
put("hash/hash", ({ cases }));

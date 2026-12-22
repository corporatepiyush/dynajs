// MD5, SHA-1, SHA-2, CRC-32 and Adler-32 written from their specifications, as references for the native ones.
const hexOf = (words, little) => words.map((w) => { const b = new Uint8Array(4); new DataView(b.buffer).setUint32(0, w >>> 0, little); return b.toHex(); }).join("");
const rotl = (x, n) => ((x << n) | (x >>> (32 - n))) >>> 0;
const rotr = (x, n) => ((x >>> n) | (x << (32 - n))) >>> 0;

// the message, a 1 bit, zeros, then the bit length in the last `tail` bytes of a block
function pad(u, block, tail, little) {
    const n = Math.ceil((u.length + 1 + tail) / block) * block, m = new Uint8Array(n), d = new DataView(m.buffer);
    m.set(u);
    m[u.length] = 0x80;
    d.setBigUint64(little ? n - 8 : n - 8, BigInt(u.length) * 8n, little);
    return d;
}

export function md5(u) {
    const S = [7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21], h = [0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476], d = pad(u, 64, 8, true);
    const K = Array.from({ length: 64 }, (_, i) => Math.floor(Math.abs(Math.sin(i + 1)) * 2 ** 32) >>> 0);
    for (let at = 0; at < d.byteLength; at += 64) {
        let [a, b, c, e] = h;
        for (let i = 0; i < 64; i++) {
            const r = i >> 4;
            const f = r === 0 ? (b & c) | (~b & e) : r === 1 ? (e & b) | (~e & c) : r === 2 ? b ^ c ^ e : c ^ (b | ~e);
            const g = r === 0 ? i : r === 1 ? (5 * i + 1) % 16 : r === 2 ? (3 * i + 5) % 16 : (7 * i) % 16;
            const next = (b + rotl((a + f + K[i] + d.getUint32(at + 4 * g, true)) >>> 0, S[4 * r + (i % 4)])) >>> 0;
            [a, e, c, b] = [e, c, b, next];
        }
        [a, b, c, e].forEach((v, i) => (h[i] = (h[i] + v) >>> 0));
    }
    return hexOf(h, true);
}

export function sha1(u) {
    const h = [0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0], d = pad(u, 64, 8, false), w = new Array(80);
    for (let at = 0; at < d.byteLength; at += 64) {
        for (let i = 0; i < 80; i++) w[i] = i < 16 ? d.getUint32(at + 4 * i) : rotl((w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]) >>> 0, 1);
        let [a, b, c, e, f] = h;
        for (let i = 0; i < 80; i++) {
            const q = Math.floor(i / 20);
            const mix = q === 0 ? (b & c) | (~b & e) : q === 2 ? (b & c) | (b & e) | (c & e) : b ^ c ^ e;
            const t = (rotl(a, 5) + mix + f + [0x5a827999, 0x6ed9eba1, 0x8f1bbcdc, 0xca62c1d6][q] + w[i]) >>> 0;
            [f, e, c, b, a] = [e, c, rotl(b, 30), a, t];
        }
        [a, b, c, e, f].forEach((v, i) => (h[i] = (h[i] + v) >>> 0));
    }
    return hexOf(h, false);
}

// the SHA-2 constants are the fraction bits of roots of the first primes: derived here with integer roots
const PRIMES = [];
for (let n = 2; PRIMES.length < 80; n++) if (PRIMES.every((p) => n % p)) PRIMES.push(n);
function root(x, k) {
    let r = 1n << BigInt(Math.ceil(x.toString(2).length / Number(k)));
    for (;;) { const next = ((k - 1n) * r + x / r ** (k - 1n)) / k; if (next >= r) return r; r = next; }
}
const M32 = 0xffffffffn, M64 = (1n << 64n) - 1n;
const K256 = PRIMES.slice(0, 64).map((p) => Number(root(BigInt(p) << 96n, 3n) & M32));
const K512 = PRIMES.map((p) => root(BigInt(p) << 192n, 3n) & M64);
const sqrt64 = (p) => root(BigInt(p) << 128n, 2n) & M64;

function sha256core(u, iv, words) {
    const h = iv.slice(), d = pad(u, 64, 8, false), w = new Array(64);
    for (let at = 0; at < d.byteLength; at += 64) {
        for (let i = 0; i < 64; i++) {
            if (i < 16) { w[i] = d.getUint32(at + 4 * i); continue; }
            const x = w[i - 15], y = w[i - 2];
            w[i] = (w[i - 16] + (rotr(x, 7) ^ rotr(x, 18) ^ (x >>> 3)) + w[i - 7] + (rotr(y, 17) ^ rotr(y, 19) ^ (y >>> 10))) >>> 0;
        }
        const v = h.slice();
        for (let i = 0; i < 64; i++) {
            const [a, b, c, , e, f, g, k] = v;
            const t1 = (k + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i]) >>> 0;
            const t2 = ((rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c))) >>> 0;
            v.pop();
            v.unshift((t1 + t2) >>> 0);
            v[4] = (v[4] + t1) >>> 0;
        }
        v.forEach((x, i) => (h[i] = (h[i] + x) >>> 0));
    }
    return hexOf(h.slice(0, words), false);
}

function sha512core(u, iv, words) {
    const rot = (x, n) => ((x >> n) | (x << (64n - n))) & M64;
    const h = iv.slice(), d = pad(u, 128, 16, false), w = new Array(80);
    for (let at = 0; at < d.byteLength; at += 128) {
        for (let i = 0; i < 80; i++) {
            if (i < 16) { w[i] = d.getBigUint64(at + 8 * i); continue; }
            const x = w[i - 15], y = w[i - 2];
            w[i] = (w[i - 16] + (rot(x, 1n) ^ rot(x, 8n) ^ (x >> 7n)) + w[i - 7] + (rot(y, 19n) ^ rot(y, 61n) ^ (y >> 6n))) & M64;
        }
        const v = h.slice();
        for (let i = 0; i < 80; i++) {
            const [a, b, c, , e, f, g, k] = v;
            const t1 = (k + (rot(e, 14n) ^ rot(e, 18n) ^ rot(e, 41n)) + ((e & f) ^ ((e ^ M64) & g)) + K512[i] + w[i]) & M64;
            const t2 = ((rot(a, 28n) ^ rot(a, 34n) ^ rot(a, 39n)) + ((a & b) ^ (a & c) ^ (b & c))) & M64;
            v.pop();
            v.unshift((t1 + t2) & M64);
            v[4] = (v[4] + t1) & M64;
        }
        v.forEach((x, i) => (h[i] = (h[i] + x) & M64));
    }
    return h.slice(0, words).map((x) => x.toString(16).padStart(16, "0")).join("");
}

const IV256 = PRIMES.slice(0, 8).map((p) => Number(sqrt64(p) >> 32n)), IV224 = PRIMES.slice(8, 16).map((p) => Number(sqrt64(p) & M32));
export const sha224 = (u) => sha256core(u, IV224, 7);
export const sha256 = (u) => sha256core(u, IV256, 8);
export const sha384 = (u) => sha512core(u, PRIMES.slice(8, 16).map(sqrt64), 6);
export const sha512 = (u) => sha512core(u, PRIMES.slice(0, 8).map(sqrt64), 8);

export function crc32(u, poly = 0xedb88320) {
    let c = 0xffffffff;
    for (const b of u) { c ^= b; for (let k = 0; k < 8; k++) c = c & 1 ? (c >>> 1) ^ poly : c >>> 1; }
    return (c ^ 0xffffffff) >>> 0;
}

export function adler32(u) {
    let a = 1, b = 0;
    for (const x of u) { a = (a + x) % 65521; b = (b + a) % 65521; }
    return ((b << 16) | a) >>> 0;
}

// published values: a reference that fails these must not judge anything
const abc = new TextEncoder().encode("abc"), nine = new TextEncoder().encode("123456789");
for (const [name, got, want] of [["md5", md5(abc), "900150983cd24fb0d6963f7d28e17f72"], ["sha1", sha1(abc), "a9993e364706816aba3e25717850c26c9cd0d89d"],
    ["sha224", sha224(abc), "23097d223405d8228642a477bda255b32aadbce4bda0b3f7e36c9da7"], ["sha256", sha256(abc), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"],
    ["sha384", sha384(abc), "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7"],
    ["sha512", sha512(abc).slice(0, 32), "ddaf35a193617abacc417349ae204131"], ["crc32", crc32(nine), 0xcbf43926]]) {
    if (got !== want) throw new Error("reference " + name + " is wrong: " + got);
}

const ALG = { md5, sha1, sha224, sha256, sha384, sha512 };
/** The shape of Node's createHash, over the references above. */
export function createHash(name) {
    const parts = [];
    return {
        update(x) { parts.push(x); return this; },
        digest(how) {
            const u = new Uint8Array(parts.reduce((n, x) => n + x.length, 0));
            let at = 0;
            for (const x of parts) { u.set(x, at); at += x.length; }
            const hex = ALG[name](u);
            return how === "hex" ? hex : Uint8Array.fromHex(hex);
        },
    };
}

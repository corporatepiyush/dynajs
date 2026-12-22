// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0x3a78);
const pick = (a) => a[r.int(a.length)];
const bitsOf = (w) => {
    const full = (1n << BigInt(w)) - 1n;
    let v = 0n;
    for (let i = 0; i < w; i += 32) v = (v << 32n) | BigInt(r());
    v &= full;
    switch (r.int(8)) {
        case 0: return 1n << BigInt(r.int(w));
        case 1: return (1n << BigInt(r.int(w))) - 1n;
        case 2: return full ^ (1n << BigInt(r.int(w)));
        case 3: return pick([0n, 1n, full, full - 1n, 1n << BigInt(w - 1)]);
        case 4: return v >> BigInt(r.int(w));
        default: return v;
    }
};
const bin = (v, w) => v.toString(2).padStart(w, "0");
const unary = [];
for (const w of [8, 16, 32, 64]) for (let i = 0; i < 700; i++) {
    const v = bitsOf(w), s = bin(v, w), k = pick([0, 1, w - 1, w, w + 1, -1, -w, r.int(200) - 100]);
    const rot = ((k % w) + w) % w;
    unary.push({
        w, v: String(v), k,
        lz: v === 0n ? w : s.indexOf("1"),
        tz: v === 0n ? w : w - 1 - s.lastIndexOf("1"),
        ones: s.split("1").length - 1,
        len: v === 0n ? 0 : v.toString(2).length,
        rev: String(BigInt("0b" + [...s].reverse().join(""))),
        bytes: w >= 16 ? String(BigInt("0b" + s.match(/.{8}/g).reverse().join(""))) : null,
        rotl: String(BigInt("0b" + s.slice(rot) + s.slice(0, rot))),
        rotr: String(BigInt("0b" + s.slice(w - rot) + s.slice(0, w - rot))),
    });
}
const wide = [];
for (const w of [32, 64]) for (let i = 0; i < 1500; i++) {
    const M = 1n << BigInt(w), a = bitsOf(w), b = bitsOf(w), c = BigInt(r.int(2));
    const sum = a + b + c, diff = a - b - c, prod = a * b;
    let y = bitsOf(w); if (y === 0n) y = 1n;
    const hi = bitsOf(w) % y, lo = bitsOf(w), n = (hi << BigInt(w)) | lo;
    wide.push({ w, a: String(a), b: String(b), c: Number(c),
        add: [String(sum % M), Number(sum / M)], sub: [String((diff + 2n * M) % M), diff < 0n ? 1 : 0], mul: [String(prod / M), String(prod % M)],
        hi: String(hi), lo: String(lo), y: String(y), div: [String(n / y), String(n % y)],
        anyHi: String(a), rem: String(((a << BigInt(w)) | lo) % y) });
}

const gcd = (a, b) => { a = a < 0n ? -a : a; b = b < 0n ? -b : b; while (b) [a, b] = [b, a % b]; return a; };
const gcds = Array.from({ length: 2000 }, () => {
    const g = bitsOf(16) % 1000n + 1n;
    let a = g * bitsOf(pick([8, 16, 32])) * (r.int(2) ? 1n : -1n), b = g * (bitsOf(pick([8, 16, 32, 64])) >> 11n);
    if (r.int(20) === 0) a = 0n;
    if (r.int(20) === 0) b = 0n;
    const d = gcd(a, b), m = a && b ? (a / d) * b : 0n;
    const l = m < 0n ? -m : m;
    return [String(a), String(b), String(d), l < 1n << 63n ? String(l) : null];
});
const modpow = (b, e, m) => { let x = 1n; b %= m; while (e) { if (e & 1n) x = (x * b) % m; b = (b * b) % m; e >>= 1n; } return x; };
function isPrime(n) {
    const N = BigInt(n);
    if (N < 2n) return false;
    const bases = [2n, 3n, 5n, 7n, 11n, 13n, 17n, 19n, 23n, 29n, 31n, 37n];
    for (const p of bases) if (N % p === 0n) return N === p;
    let d = N - 1n, s = 0n;
    while (!(d & 1n)) { d >>= 1n; s++; }
    return bases.every((a) => { let x = modpow(a, d, N); if (x === 1n || x === N - 1n) return true; for (let i = 1n; i < s; i++) { x = (x * x) % N; if (x === N - 1n) return true; } return false; });
}
const primeInputs = [...Array(1200).keys(), 561, 1105, 1729, 2465, 2821, 6601, 8911, 25326001, 3215031751, 2147483647, 4294967291, 4294967295, 4294967297,
    9007199254740881, 9007199254740991, 999999000001, 1000003 * 1000033, 94906249 * 94906249];
for (let i = 0; i < 800; i++) primeInputs.push(pick([r(), r() * 2 + 1, (r() % 2097152) * 4294967296 + r()]));
const primes = primeInputs.map((n) => [n, isPrime(n) ? 1 : 0]);
function factor(n) { const out = []; for (let p = 2; p * p <= n; p += p === 2 ? 1 : 2) while (n % p === 0) { out.push(p); n /= p; } if (n > 1) out.push(n); return out; }
const factors = [];
for (let i = 2; i < 600; i++) factors.push([i, factor(i)]);
for (let i = 0; i < 700; i++) { const n = pick([r(), (r() % 100000) * (r() % 100000) + 2, 2 ** (1 + r.int(50)), r() * 1024]); if (n >= 2) factors.push([n, factor(n)]); }
const factorials = [];
let f = 1n;
for (let n = 0; n <= 300; n++) { if (n) f *= BigInt(n); factorials.push([n, String(f)]); }
const choose = [];
for (let n = 0; n <= 56; n++) { let c = 1n; for (let k = 0; k <= n; k++) { if (c <= BigInt(Number.MAX_SAFE_INTEGER)) choose.push([n, k, Number(c)]); c = (c * BigInt(n - k)) / BigInt(k + 1); } }

// statistics on integer data, so the reference sums are exact
const stats = Array.from({ length: 600 }, (_, i) => {
    const n = 2 + r.int(i % 50 === 0 ? 3000 : 40), scale = pick([1, 4, 1024]);
    const a = Array.from({ length: n }, () => (r.int(2001) - 1000) / scale), b = Array.from({ length: n }, () => (r.int(2001) - 1000) / scale);
    const sum = (x) => x.reduce((p, q) => p + q, 0);
    const ma = sum(a) / n, mb = sum(b) / n;
    const sxx = sum(a.map((x) => (x - ma) ** 2)), syy = sum(b.map((x) => (x - mb) ** 2)), sxy = sum(a.map((x, k) => (x - ma) * (b[k] - mb)));
    const s = [...a].sort((x, y) => x - y);
    const quant = (q) => { const h = (n - 1) * q, lo = Math.floor(h); return s[lo] + (h - lo) * (s[Math.min(n - 1, lo + 1)] - s[lo]); };
    const q = pick([0, 0.25, 0.5, 0.75, 1, r() / 4294967296]);
    return { a, b, sum: sum(a), mean: ma, varS: sxx / (n - 1), varP: sxx / n, cov: sxy / (n - 1), corr: sxx && syy ? sxy / Math.sqrt(sxx * syy) : null,
        median: quant(0.5), q, quantile: quant(q), min: s[0], max: s[n - 1] };
});
put("mathx/mathx", ({ unary, wide, gcds, primes, factors, factorials, choose, stats }));

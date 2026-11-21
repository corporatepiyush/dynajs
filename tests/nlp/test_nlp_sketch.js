// covers: contract dyna:nlp.MinHash contract dyna:nlp.MinHashBatch contract dyna:nlp.MinHashBatchOffload contract dyna:nlp.MinHashOfHashes contract dyna:nlp.MinHashJaccard contract dyna:nlp.SimHash contract dyna:nlp.SimHashBatch contract dyna:nlp.SimHashBatchOffload contract dyna:nlp.SimHashOfHashes c:src/modules/nlp/nlp-sketch.c
// flags: --test-hooks
// Oracles: goldens that equal the C goldens of tests/nlp/test_sketchk.c (formats "features v1" and "MinHash v1" are frozen); a BigInt transliteration of
// Algorithm 1 of arXiv 1704.04370 and of Charikar SimHash over caller hashes; word shingles rebuilt with dyna:hash XXHash64 (seeded), which shares no
// code path with the binding. Batch and Offload are held to the single calls. Rule 18: hostile getters/Proxy/valueOf, NUL, lone surrogates, invalid
// UTF-8, limit edges, detach/overwrite/collect in flight, the native memory limit (feature buffers are counted).
// Mutants run red here: seed ignored, a batch row offset, a copied row offset, weights length unchecked, byte rows borrowed, offload UTF-8 unchecked.
import { suite } from "../lib/kit.js";
import * as N from "dyna:nlp";
import { XXHash64 } from "dyna:hash";
import { Exec, args, parStats } from "dyna:sys";
import * as file from "dyna:file";

const t = suite("nlp-sketch");
const te = new TextEncoder();
const TEXT = "The quick brown fox jumps over the lazy dog. 中文 Été";
const arr = (x) => Array.from(x);
const same = (a, fn, want) => a.eq(a.throws(fn), want, "the thrown value");
const U64 = (x) => BigInt.asUintN(64, x);
const EMPTY = 0xffffffff;

const mix = (z) => {
    z = U64((z ^ (z >> 30n)) * 0xbf58476d1ce4e5b9n);
    z = U64((z ^ (z >> 27n)) * 0x94d049bb133111ebn);
    return z ^ (z >> 31n);
};
function modelMinHash(hashes, seed, k) {
    const sm = mix(U64(BigInt(seed)) ^ 0x6a09e667f3bcc908n);
    const set = [...new Set(arr(hashes))];
    const best = new Array(k).fill(null);
    let filled = 0;
    for (let i = 0; i < 2 * k && filled < k && set.length; i++) {
        for (const h of set) {
            const x = mix(h ^ sm), y = mix(U64(x + BigInt(i + 1) * 0x9e3779b97f4a7c15n));
            let print = x >> 32n;
            if (print === 0xffffffffn) print = 0xfffffffen;
            const b = i < k ? Number(((y >> 32n) * BigInt(k)) >> 32n) : i - k;
            const key = (BigInt(i) << 64n) | ((y & 0xffffffffn) << 32n) | print;
            if (best[b] === null) filled++;
            if (best[b] === null || key < best[b]) best[b] = key;
        }
    }
    return Uint32Array.from(best, (v) => (v === null ? EMPTY : Number(v & 0xffffffffn)));
}
function modelSimHash(hashes, weights) {
    let v = 0n;
    for (let b = 0n; b < 64n; b++) {
        let sum = 0n;
        hashes.forEach((h, i) => {
            const w = BigInt(weights ? weights[i] : 1);
            sum += (h >> b) & 1n ? w : -w;
        });
        if (sum > 0n) v |= 1n << b;
    }
    return v;
}
const xx = (bytes, seed) => XXHash64(bytes, seed, { as: "bigint" });
const le = (h) => {
    const b = new Uint8Array(8);
    for (let i = 0; i < 8; i++) b[i] = Number((h >> BigInt(8 * i)) & 0xffn);
    return b;
};
function wordShingles(words, size, seed) {
    const h = words.map((w) => xx(te.encode(w), seed));
    const m = Math.min(size, h.length), out = [];
    for (let i = 0; m && i + m <= h.length; i++) {
        if (m === 1) { out.push(h[i]); continue; }
        const b = new Uint8Array(8 * m);
        for (let j = 0; j < m; j++) b.set(le(h[i + j]), 8 * j);
        out.push(xx(b, seed));
    }
    return BigUint64Array.from(out);
}

let state = 0x9e3779b9;
const rnd = (n) => { state = (state * 48271) % 2147483647; return state % n; };
const rnd64 = () => (BigInt(rnd(2147483647)) << 40n) ^ (BigInt(rnd(2147483647)) << 20n) ^ BigInt(rnd(2147483647));
const WORDS = ["alpha", "beta", "gamma", "delta", "x", "y2", "snake_case", "été", "σοφ", "straße", "42", "zz"];
const words = (max) => Array.from({ length: rnd(max + 1) }, () => WORDS[rnd(WORDS.length)]);
const SEPS = [" ", ", ", ". ", "\n", " - ", "\u0000", "! ", "\ud800", "  "];
const sentence = (w) => w.map((x) => (rnd(3) === 0 && /^[a-z]+$/.test(x) ? x.toUpperCase() : x) + SEPS[rnd(SEPS.length)]).join("");

t.test("goldens: the pinned C values (formats frozen)", (a) => {
    a.eq(N.SimHash(TEXT), 0xeb5e06a844f6e048n, "SimHash word 2 seed 0");
    a.eq(N.SimHash(TEXT, { feature: "char", size: 4, seed: 42 }), 0xd5a406ed37a9f591n, "SimHash char 4 seed 42");
    a.deep(arr(N.MinHash(TEXT, { numHashes: 16, seed: 42 })), [0x56700d06, 0x2f83146f, 0x8a4fb576, 0x56700d06, 0xe7ba1b72, 0x553b4886, 0xe7ba1b72, 0x31836ba4,
        0x2f83146f, 0x84ddd468, 0xccf898ee, 0x84ddd468, 0x2f83146f, 0x31836ba4, 0x3fbbb641, 0xe7ba1b72], "MinHash word 2 seed 42");
    a.deep(arr(N.MinHashOfHashes(BigUint64Array.of(1n, 2n, 0xffffffffffffffffn), { numHashes: 16 })), [0xaee03aee, 0x4de9859a, 0x5d0c509c, 0x5d0c509c, 0x4de9859a, 0xaee03aee,
        0xaee03aee, 0xaee03aee, 0xaee03aee, 0x4de9859a, 0x4de9859a, 0x5d0c509c, 0x5d0c509c, 0x4de9859a, 0xaee03aee, 0x5d0c509c], "MinHashOfHashes of {1, 2, max}");
});

t.test("defaults: word shingles of 2, seed 0, 128 hashes", (a) => {
    const s = N.MinHash(TEXT);
    a.ok(s instanceof Uint32Array && s.length === 128, "128 slots");
    a.deep(arr(s), arr(N.MinHash(TEXT, { feature: "word", size: 2, seed: 0, numHashes: 128 })), "explicit defaults");
    a.deep(arr(s), arr(N.MinHash(TEXT, {})), "empty options");
    a.deep(arr(s), arr(N.MinHash(TEXT, undefined)), "undefined options");
    a.deep(arr(s), arr(N.MinHash(TEXT, { seed: undefined, size: undefined })), "undefined members");
    a.eq(N.SimHash(TEXT), N.SimHash(TEXT, { feature: "word", size: 2, seed: 0n }));
    a.ok(N.SimHash(TEXT) !== N.SimHash(TEXT, { size: 1 }), "size matters");
});

t.test("MinHashOfHashes and SimHashOfHashes equal the BigInt models", (a) => {
    for (let it = 0; it < 40; it++) {
        const k = 16 + rnd(it % 5 === 0 ? 200 : 20);
        const n = it < 4 ? it : rnd(it % 7 === 0 ? 700 : 40);
        const pool = Array.from({ length: 1 + rnd(n + 1) }, rnd64);
        const h = BigUint64Array.from({ length: n }, () => (rnd(2) ? pool[rnd(pool.length)] : rnd64()));
        const seed = rnd(2) ? 0 : rnd(1 << 30);
        if (n * k < 40000) a.deep(arr(N.MinHashOfHashes(h, { numHashes: k, seed })), arr(modelMinHash(h, seed, k)), "minhash it " + it + " k " + k + " n " + n);
        if (n < 300) {
            a.eq(N.SimHashOfHashes(h), modelSimHash(arr(h)), "simhash it " + it);
            const w = Int32Array.from({ length: n }, () => (rnd(3) === 0 ? (rnd(2) ? 2147483647 : -2147483648) : rnd(9) - 4));
            a.eq(N.SimHashOfHashes(h, w), modelSimHash(arr(h), w), "weighted it " + it);
        }
    }
    a.eq(N.SimHashOfHashes(new BigUint64Array(0)), 0n);
    a.eq(N.SimHashOfHashes(new BigUint64Array(0), new Int32Array(0)), 0n);
    a.ok(arr(N.MinHashOfHashes(new BigUint64Array(0))).every((x) => x === EMPTY), "no hashes, all empty");
    const big = BigUint64Array.from({ length: 100000 }, (_, i) => BigInt(i % 40000));
    const once = BigUint64Array.from({ length: 40000 }, (_, i) => BigInt(39999 - i));
    a.deep(arr(N.MinHashOfHashes(big)), arr(N.MinHashOfHashes(once)), "repeats and order across the 16K blocks");
    let ones = 0n;
    const half = BigUint64Array.from({ length: 50001 }, (_, i) => (i < 25001 ? 0xffffffffffffffffn : 0n));
    ones = N.SimHashOfHashes(half);
    a.eq(ones, 0xffffffffffffffffn, "a majority of one across blocks");
    a.eq(N.SimHashOfHashes(half, new Int32Array(50001).fill(3)), ones, "unit weights");
});

t.test("text shingles equal XXHash64 rebuilt word by word", (a) => {
    for (let it = 0; it < 150; it++) {
        const w = words(it % 10 === 0 ? 600 : 12);
        const text = sentence(w), size = 1 + rnd(it % 4 === 0 ? 16 : 3), seed = rnd(2) ? 0 : rnd(1 << 28);
        const h = wordShingles(w, size, seed), o = { size, seed };
        const label = "it " + it + " size " + size + " " + JSON.stringify(text.slice(0, 60));
        a.eq(N.SimHash(text, o), N.SimHashOfHashes(h), "simhash " + label);
        a.deep(arr(N.MinHash(text, { ...o, numHashes: 32 })), arr(N.MinHashOfHashes(h, { seed, numHashes: 32 })), "minhash " + label);
    }
});

t.test("text types: bytes, NUL, lone surrogates, empty, views", (a) => {
    a.eq(N.SimHash(te.encode(TEXT)), N.SimHash(TEXT), "bytes");
    a.eq(N.SimHash("a\u0000b"), N.SimHash("a b"), "NUL separates");
    a.eq(N.SimHash(te.encode("a\u0000b")), N.SimHash("a b"), "NUL byte");
    a.eq(N.SimHash("a\ud800b"), N.SimHash("a b"), "a lone surrogate is U+FFFD, which separates");
    a.eq(N.SimHash("a\udc00b", { feature: "char", size: 3 }), N.SimHash("a b", { feature: "char", size: 3 }), "lone low surrogate, chars");
    a.eq(N.SimHash("😀", { size: 1 }), N.SimHash(te.encode("\u{1F600}"), { size: 1 }), "a paired surrogate stays one symbol");
    a.eq(N.SimHash("é x"), N.SimHash(te.encode("é x")), "a Latin-1 string");
    a.eq(N.SimHash(""), 0n);
    a.eq(N.SimHash("  ,.! "), 0n);
    a.ok(arr(N.MinHash("")).every((x) => x === EMPTY), "empty signature");
    const bytes = te.encode("xx" + TEXT + "yy");
    a.eq(N.SimHash(bytes.subarray(2, bytes.length - 2)), N.SimHash(TEXT), "subarray");
    a.eq(N.SimHash(new DataView(bytes.buffer, 2, bytes.length - 4)), N.SimHash(TEXT), "DataView");
    a.eq(N.SimHash(bytes.slice(2, bytes.length - 2).buffer), N.SimHash(TEXT), "ArrayBuffer");
    const sab = new Uint8Array(new SharedArrayBuffer(bytes.length - 4));
    sab.set(bytes.subarray(2, bytes.length - 2));
    a.eq(N.SimHash(sab), N.SimHash(TEXT), "SharedArrayBuffer view");
    a.throws(() => N.SimHash(Uint8Array.of(97, 0xff)), RangeError);
    a.throws(() => N.MinHash(Uint8Array.of(0xed, 0xa0, 0x80)), RangeError);
    for (const bad of [undefined, null, 5, {}, ["a"], new Uint16Array(2), 1n]) {
        a.throws(() => N.SimHash(bad), TypeError);
        a.throws(() => N.MinHash(bad), TypeError);
    }
    const long = "word ".repeat(300000) + "é́ ＡＢ end";
    a.eq(N.SimHash(long), N.SimHash(te.encode(long)), "a long string and its bytes");
    a.eq(N.SimHash("x".repeat(1 << 20), { size: 1 }), N.SimHashOfHashes(BigUint64Array.of(xx(te.encode("x".repeat(1 << 20)), 0))), "one 1 MiB word");
});

t.test("options: names, types and limit edges", (a) => {
    const text = "a b c d e";
    for (const fn of [N.MinHash, N.SimHash]) {
        for (const size of [1, 16]) fn(text, { size });
        for (const size of [0, 17, 1.5, -1, NaN, Infinity, 2 ** 32 + 1]) a.throws(() => fn(text, { size }), RangeError);
        a.throws(() => fn(text, { feature: "words" }), RangeError);
        a.throws(() => fn(text, { feature: "wor\u0000" }), RangeError);
        a.throws(() => fn(text, { feature: 5 }), TypeError);
        a.throws(() => fn(text, { sizes: 2 }), TypeError);
        a.throws(() => fn(text, 5), TypeError);
        a.throws(() => fn(text, null), TypeError);
        for (const seed of [-1, 1.5, 2 ** 53, NaN]) a.throws(() => fn(text, { seed }), RangeError);
        for (const seed of ["1", {}, true, null]) a.throws(() => fn(text, { seed }), TypeError);
        fn(text, { seed: 2 ** 53 - 1 });
    }
    for (const numHashes of [16, 17, 4096]) {
        a.eq(N.MinHash(text, { numHashes }).length, numHashes);
        a.eq(N.MinHashOfHashes(BigUint64Array.of(1n), { numHashes }).length, numHashes);
    }
    for (const numHashes of [0, 15, 4097, 16.5, -16]) {
        a.throws(() => N.MinHash(text, { numHashes }), RangeError);
        a.throws(() => N.MinHashOfHashes(BigUint64Array.of(1n), { numHashes }), RangeError);
        a.throws(() => N.MinHashBatch([], { numHashes }), RangeError);
    }
    a.throws(() => N.SimHash(text, { numHashes: 64 }), TypeError);
    a.throws(() => N.SimHashBatch([], { numHashes: 64 }), TypeError);
    a.throws(() => N.MinHashOfHashes(new BigUint64Array(1), { size: 2 }), TypeError);
    a.throws(() => N.MinHashOfHashes(new BigUint64Array(1), 7), TypeError);
    const s = (seed) => arr(N.MinHash(text, { seed }));
    a.deep(s(-1n), s(2n ** 64n - 1n), "a bigint seed is taken mod 2^64");
    a.deep(s(2n ** 64n + 7n), s(7), "7 as number and bigint");
    a.ok(String(s(7)) !== String(s(8)), "the seed changes the signature");
    a.ok(N.SimHash(text, { seed: 7 }) !== N.SimHash(text, { seed: 8 }), "the seed changes SimHash");
    a.ok(String(arr(N.MinHashOfHashes(BigUint64Array.of(5n), { seed: 7 }))) !== String(arr(N.MinHashOfHashes(BigUint64Array.of(5n), { seed: 8 }))), "and OfHashes");
    a.ok(String(s(2 ** 53 - 1)) !== String(s(2 ** 53 - 2)), "all 53 bits count");
});

t.test("hostile options: getters, valueOf, Proxy, order", (a) => {
    const SENT = new Error("sentinel");
    for (const key of ["feature", "size", "seed", "numHashes"]) {
        const o = {};
        Object.defineProperty(o, key, { enumerable: true, get() { throw SENT; } });
        same(a, () => N.MinHash("a", o), SENT);
        same(a, () => N.MinHashBatch(["a"], o), SENT);
    }
    for (const key of ["size", "numHashes"]) same(a, () => N.MinHash("a", { [key]: { valueOf() { throw SENT; } } }), SENT);
    a.throws(() => N.MinHash("a", { size: 1n }), TypeError);
    a.eq(N.SimHash("a b c", { size: { valueOf: () => 3 } }), N.SimHash("a b c", { size: 3 }), "valueOf is honoured");
    same(a, () => N.SimHash("a", new Proxy({}, { ownKeys() { throw SENT; } })), SENT);
    const log = [];
    N.MinHash("a", new Proxy({ size: 2 }, { get(t_, k) { log.push(String(k)); return t_[k]; } }));
    a.deep(log, ["feature", "size", "seed", "numHashes"], "each option read once, in order");
    const bytes = te.encode("one two three");
    const want = N.SimHash(bytes);
    const o = { get size() { bytes.buffer.transfer(); return 2; } };
    a.throws(() => N.SimHash(bytes, o), TypeError);
    a.eq(want, N.SimHash("one two three"));
    const h = BigUint64Array.of(1n, 2n);
    a.throws(() => N.MinHashOfHashes(h, { get seed() { h.buffer.transfer(); return 0; } }), TypeError, "hashes detached by an option getter");
});

t.test("OfHashes and Jaccard argument types", (a) => {
    for (const bad of [undefined, null, [1n], new BigInt64Array(1), new Uint32Array(2), new ArrayBuffer(8), "1"]) {
        a.throws(() => N.MinHashOfHashes(bad), TypeError);
        a.throws(() => N.SimHashOfHashes(bad), TypeError);
    }
    const h = new BigUint64Array(3);
    for (const bad of [null, [1, 1, 1], new Uint32Array(3), new BigInt64Array(3), 3]) a.throws(() => N.SimHashOfHashes(h, bad), TypeError);
    for (const n of [0, 2, 4]) a.throws(() => N.SimHashOfHashes(h, new Int32Array(n)), RangeError);
    N.SimHashOfHashes(h, undefined);
    const rab = new ArrayBuffer(16, { maxByteLength: 64 });
    const fixed = new BigUint64Array(rab, 0, 2);
    rab.resize(8);
    a.throws(() => N.MinHashOfHashes(fixed), TypeError);
    a.throws(() => N.SimHashOfHashes(fixed), TypeError);
    const s = N.MinHash("a b c"), u = N.MinHash("d e f");
    a.eq(N.MinHashJaccard(s, s), 1);
    a.eq(N.MinHashJaccard(s, u), 0);
    a.ok(Number.isNaN(N.MinHashJaccard(N.MinHash(""), N.MinHash(""))), "two empty");
    a.eq(N.MinHashJaccard(s, N.MinHash("")), 0);
    a.ok(Number.isNaN(N.MinHashJaccard(new Uint32Array(0), new Uint32Array(0))), "no slots");
    a.eq(N.MinHashJaccard(Uint32Array.of(1, 2, 3, 4), Uint32Array.of(1, 2, 9, 9)), 0.5);
    a.eq(N.MinHashJaccard(Uint32Array.of(EMPTY, 2), Uint32Array.of(EMPTY, 2)), 0.5, "an empty slot never matches");
    a.throws(() => N.MinHashJaccard(s, s.subarray(0, 127)), RangeError);
    for (const bad of [undefined, [1], new Int32Array(128), new Float32Array(128)]) {
        a.throws(() => N.MinHashJaccard(bad, s), TypeError);
        a.throws(() => N.MinHashJaccard(s, bad), TypeError);
    }
});

t.test("accuracy: near duplicates score high, unrelated texts low", (a) => {
    const base = Array.from({ length: 400 }, (_, i) => "w" + ((i * 7919) % 1009));
    const edit = base.slice();
    edit[100] = "changed";
    edit.splice(300, 1);
    const other = Array.from({ length: 400 }, (_, i) => "q" + i);
    const sa = N.MinHash(base.join(" ")), sb = N.MinHash(edit.join(" "));
    a.ok(N.MinHashJaccard(sa, sb) > 0.9, "two edits in 400 words");
    a.ok(N.MinHashJaccard(sa, N.MinHash(other.join(" "))) < 0.1, "unrelated");
    const bits = (x, y) => { let d = 0; for (let v = x ^ y; v; v >>= 1n) d += Number(v & 1n); return d; };
    const fa = N.SimHash(base.join(" "));
    a.ok(bits(fa, N.SimHash(edit.join(" "))) <= 7, "SimHash near: " + bits(fa, N.SimHash(edit.join(" "))));
    a.ok(bits(fa, N.SimHash(other.join(" "))) >= 16, "SimHash far: " + bits(fa, N.SimHash(other.join(" "))));
});

const KINDS = [
    () => sentence(words(20)),
    () => te.encode(sentence(words(8))),
    () => "",
    () => "plain ascii words " + rnd(1000),
    () => "中文分词 " + rnd(10),
    () => sentence(words(400)),
];
const many = (n) => Array.from({ length: n }, () => KINDS[rnd(n > 100 ? 5 : 6)]());
const rowsOf = (flat, n, k) => Array.from({ length: n }, (_, i) => arr(flat.subarray(i * k, (i + 1) * k)));
const OPTS = [undefined, { numHashes: 16, size: 1 }, { feature: "char", size: 4, seed: 9n }, { numHashes: 33 }];

t.test("batch equals the single calls, row by row, split over cpus", (a) => {
    const before = parStats().spawned;
    for (const n of [0, 1, 2, 7, 3000]) {
        const texts = many(n);
        for (const o of OPTS) {
            if (n === 3000 && o !== undefined && o !== OPTS[2]) continue;
            const k = o?.numHashes ?? 128, simO = o && { ...o };
            if (simO) delete simO.numHashes;
            const m = N.MinHashBatch(texts, o);
            a.ok(m instanceof Uint32Array && m.length === n * k, "minhash shape " + n);
            a.deep(rowsOf(m, n, k), texts.map((x) => arr(N.MinHash(x, o))), "minhash rows n " + n);
            const s = N.SimHashBatch(texts, simO);
            a.ok(s instanceof BigUint64Array && s.length === n, "simhash shape " + n);
            a.deep(arr(s), texts.map((x) => N.SimHash(x, simO)), "simhash rows n " + n);
        }
    }
    a.ok(parStats().spawned > before || parStats().budget < 2, "a large batch used more than one thread");
});

t.test("batch errors: arguments, limits, the failing input index", (a) => {
    for (const bad of [undefined, null, "a", 5]) {
        a.throws(() => N.MinHashBatch(bad), TypeError);
        a.throws(() => N.SimHashBatch(bad), TypeError);
    }
    a.throws(() => N.SimHashBatch(["a", 5]), TypeError);
    a.throws(() => N.SimHashBatch(["a", ["b"]]), TypeError);
    a.throws(() => N.SimHashBatch(["a", Uint8Array.of(0xff)]), RangeError);
    let reads = 0;
    const huge = new Proxy([], { get(t_, k) { if (k === "length") return 2 ** 24 + 1; reads++; return "a"; } });
    a.throws(() => N.SimHashBatch(huge), RangeError);
    const slots = new Proxy([], { get(t_, k) { if (k === "length") return 65537; reads++; return "a"; } });
    a.throws(() => N.MinHashBatch(slots, { numHashes: 4096 }), RangeError);
    a.eq(reads, 0, "limits are checked before any element is read");
    const SENT = new Error("sentinel");
    same(a, () => N.SimHashBatch(new Proxy(["a", "b"], { get(t_, k) { if (k === "1") throw SENT; return t_[k]; } })), SENT);
    same(a, () => N.SimHashBatch(new Proxy([], { get(t_, k) { if (k === "length") throw SENT; return t_[k]; } })), SENT);
});

t.test("byte rows are copied as they are read: a later getter cannot change an earlier row", async (a) => {
    for (const fn of [N.SimHashBatch, N.SimHashBatchOffload, (x) => N.MinHashBatch(x, { numHashes: 16 })]) {
        const first = te.encode("one two three four"), copy = first.slice();
        const view = new Uint8Array(first);
        const inputs = [view, "x", "y"];
        Object.defineProperty(inputs, 1, { get() { view.fill(0xff); return "five six"; } });
        Object.defineProperty(inputs, 2, { get() { first.fill(0x7a); view.fill(0x78); return "seven"; } });
        const got = fn(inputs);
        a.deep(arr(await got), arr(await fn([copy, "five six", "seven"])));
    }
});

t.test("offload equals the synchronous calls; overwrite, detach and collect in flight", async (a) => {
    for (const n of [0, 1, 5, 600]) {
        for (const o of [undefined, OPTS[2]]) {
            const texts = many(n);
            const copy = texts.map((x) => (typeof x === "string" ? x : x.slice()));
            const pm = N.MinHashBatchOffload(texts, o), ps = N.SimHashBatchOffload(texts, o);
            a.ok(pm instanceof Promise && ps instanceof Promise);
            for (const x of texts) if (x instanceof Uint8Array && x.length) { x.fill(0xff); x.buffer.transfer(); }
            texts.length = 0;
            gc();
            const noise = Array.from({ length: 200 }, (_, i) => "z".repeat(300) + i);
            a.deep(arr(await pm), arr(N.MinHashBatch(copy, o)), "minhash n " + n + " " + noise.length);
            a.deep(arr(await ps), arr(N.SimHashBatch(copy, o)), "simhash n " + n);
        }
    }
    const several = [many(300), [], many(900), many(2)];
    const got = await Promise.all(several.map((x) => N.SimHashBatchOffload(x)));
    several.forEach((x, i) => a.deep(arr(got[i]), arr(N.SimHashBatch(x)), "batch " + i + " in flight with others"));
});

t.test("offload errors reject: arguments, options, UTF-8 and the input index", async (a) => {
    for (const fn of [N.SimHashBatchOffload, N.MinHashBatchOffload]) {
        for (const [bad, o, want] of [[undefined, undefined, TypeError], [["a", 5], undefined, TypeError], [["a"], { size: 0 }, RangeError], [["a"], { nope: 1 }, TypeError]]) {
            const p = fn(bad, o);
            a.ok(p instanceof Promise, "never a synchronous throw");
            await a.rejects(p, want);
        }
        const e = await a.rejects(fn(["ok", "fine", Uint8Array.of(97, 0xff)]), RangeError);
        a.match(e?.message, /input 2 .*offset 1/);
        const first = await a.rejects(fn([Uint8Array.of(0xff), Uint8Array.of(0xfe)]), RangeError);
        a.match(first?.message, /input 0 /, "the first bad input");
        const SENT = new Error("sentinel");
        a.eq(await a.rejects(fn(["a"], { get size() { throw SENT; } })), SENT);
    }
    await a.rejects(N.MinHashBatchOffload(new Array(65537).fill("a"), { numHashes: 4096 }), RangeError);
});

t.test("the native memory limit counts feature buffers", (a) => {
    const dir = file.makeTempDir("nlp-sketch-");
    const child = `${dir}/limit.js`;
    file.writeFile(child, `
import { setNativeMemoryLimit } from "dyna:sys";
import * as N from "dyna:nlp";
const word = "a".repeat(4 << 20), compat = "\\uff21".repeat(1 << 20);
const small = N.SimHash("a b c");
setNativeMemoryLimit(1 << 20);
const out = [];
for (const f of [() => N.SimHash(word), () => N.MinHash(word), () => N.SimHash(compat), () => N.SimHashBatch([compat]), () => N.MinHashBatch(["a"], { numHashes: 4096 })]) {
    try { f(); out.push("ran"); } catch (e) { out.push(/out of memory/.test(e.message) ? "oom" : e.message); }
}
out.push(N.SimHash("a b c") === small ? "still works" : "broken");
print(out.join(","));
`);
    const r = Exec(args()[0], ["-m", child], { timeoutMs: 60000 });
    a.eq(r.code, 0, String(r.stderr));
    a.eq(String(r.stdout).trim(), "oom,oom,oom,oom,ran,still works");
    file.removeAll(dir);
});

await t.run();

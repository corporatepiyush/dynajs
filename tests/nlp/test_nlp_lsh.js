// covers: contract dyna:nlp.MinHashLSH c:src/modules/nlp/nlp-lsh.c c:src/core/sketchk/sketchk-lsh.c
// Oracle: a model that keeps the signatures and calls two rows a match exactly when every slot of one band is equal (the binding compares band hashes),
// over tiny slot alphabets so bands collide; rebuilds come from removing most entries. Rule 18: hostile getters/Proxy/valueOf, id and option limits,
// detached, shared and subclassed inputs, close, the native memory limit. Interrupt and allocation sweeps are in test_nlp_sketch_isweep.c.
// Candidate rates against true Jaccard are measured here and quoted in nlp.d.ts.
// Mutants run red here: reserved or non-integer or out-of-range ids accepted, bands without rows, bands * rows unchecked, addMany length unchecked,
// queryMany offsets, remove acting as has, bands and rows getters swapped, index memory outside the native limit.
// Not provable here: the seed reaching the index (bands match exactly under every seed; the C goldens pin the hash) and the private copy of a shared
// signature (only a rolled-back addMany reads it twice).
import { suite } from "../lib/kit.js";
import { MinHashLSH, MinHash, MinHashBatch, MinHashOfHashes } from "dyna:nlp";
import { Exec, args } from "dyna:sys";
import * as file from "dyna:file";

const t = suite("nlp-lsh");
const EMPTY = 0xffffffff;
const NOID = 0xffffffffffffffffn;
const arr = (x) => Array.from(x);
const list = (x) => arr(x).join(",");

let seed = 0x1234567;
const rnd = (n) => { seed ^= seed << 13; seed >>>= 0; seed ^= seed >>> 17; seed ^= seed << 5; seed >>>= 0; return seed % n; };

class Model {
    constructor(bands, rows) { this.bands = bands; this.rows = rows; this.m = new Map(); }
    query(sig) {
        if (sig.every((v) => v === EMPTY)) return [];
        const hit = [];
        for (const [id, s] of this.m) {
            for (let b = 0; b < this.bands; b++) {
                let same = true;
                for (let r = b * this.rows; r < (b + 1) * this.rows; r++) same = same && s[r] === sig[r];
                if (same) { hit.push(id); break; }
            }
        }
        return hit.sort((a, b) => (a < b ? -1 : a > b ? 1 : 0));
    }
}
const randSig = (k, alphabet) => {
    const s = new Uint32Array(k);
    for (let i = 0; i < k; i++) s[i] = rnd(alphabet);
    if (rnd(16) === 0) s[rnd(k)] = EMPTY;
    return s;
};
const idOf = (i) => (i % 3 === 0 ? BigInt(i) : i % 3 === 1 ? NOID - 1n - BigInt(i) : BigInt(i) << 40n);

function differential(a, opts, alphabet, steps) {
    const L = new MinHashLSH(opts), k = L.numHashes, M = new Model(L.bands, L.rows);
    const check = (what) => {
        a.eq(L.size, M.m.size, what + " size");
        const q = rnd(2) && M.m.size ? arr(M.m.values())[rnd(M.m.size)] : randSig(k, alphabet);
        a.eq(list(L.query(q)), list(M.query(q)), what + " query");
    };
    for (let step = 0; step < steps; step++) {
        const op = rnd(10);
        if (op < 3) {
            const i = rnd(300), id = idOf(i), s = randSig(k, alphabet);
            const passed = i % 3 !== 1 && id <= 9007199254740991n && rnd(2) ? Number(id) : id;
            if (M.m.has(id)) a.throws(() => L.add(passed, s), RangeError, "duplicate add");
            else { L.add(passed, s); M.m.set(id, s); }
        } else if (op < 5) {
            const n = 1 + rnd(rnd(3) ? 5 : 150), ids = new BigUint64Array(n), sigs = new Uint32Array(n * k), seen = new Set();
            let bad = false;
            for (let j = 0; j < n; j++) {
                ids[j] = idOf(n > 5 ? 300 + step * 200 + j : rnd(300));
                const s = randSig(k, alphabet);
                sigs.set(s, j * k);
                bad = bad || M.m.has(ids[j]) || seen.has(ids[j]);
                seen.add(ids[j]);
            }
            if (bad) a.throws(() => L.addMany(ids, sigs), RangeError, "addMany with a duplicate adds nothing");
            else { L.addMany(ids, sigs); for (let j = 0; j < n; j++) M.m.set(ids[j], sigs.slice(j * k, (j + 1) * k)); }
        } else if (op < 8) {
            const keys = arr(M.m.keys()), all = op === 7 && rnd(4) === 0;
            const n = all ? Math.floor(keys.length * 0.8) : 1 + rnd(3);
            for (let j = 0; j < n; j++) {
                const id = keys.length && (all || rnd(4)) ? keys[all ? j : rnd(keys.length)] : idOf(rnd(300));
                a.eq(L.has(id), M.m.has(id), "has");
                a.eq(L.remove(id), M.m.delete(id), "remove");
            }
        } else {
            const rows = rnd(6), q = new Uint32Array(rows * k), want = [], off = [0];
            for (let r = 0; r < rows; r++) {
                const s = rnd(2) && M.m.size ? arr(M.m.values())[rnd(M.m.size)] : randSig(k, alphabet);
                q.set(s, r * k);
                want.push(...M.query(s));
                off.push(want.length);
            }
            const got = L.queryMany(q);
            a.ok(got.offsets instanceof Uint32Array && got.ids instanceof BigUint64Array, "queryMany types");
            a.eq(list(got.offsets), list(off), "queryMany offsets");
            a.eq(list(got.ids), list(want), "queryMany ids");
        }
        check("step " + step);
    }
    for (const [id, s] of M.m) a.ok(L.has(id) && L.query(s).includes(id), "every live entry finds itself");
    L.close();
}

t.test("differential: bands compared slot by slot, with rebuilds", (a) => {
    differential(a, { numHashes: 16, bands: 4, rows: 2 }, 2, 500);
    differential(a, { numHashes: 16, bands: 2, rows: 8, seed: 7 }, 2, 300);
    differential(a, { numHashes: 17, bands: 17, rows: 1, seed: 2n ** 63n }, 40, 300);
    differential(a, { numHashes: 32, bands: 5, rows: 3 }, 3, 300);
});

t.test("bands and rows from numHashes and threshold", (a) => {
    const shape = (o) => { const L = new MinHashLSH(o); return L.numHashes + ":" + L.bands + "x" + L.rows; };
    a.eq(shape(), "128:9x13", "defaults");
    a.eq(shape({}), "128:9x13");
    a.eq(shape({ threshold: 0.8, numHashes: 128, seed: 5 }), "128:9x13");
    a.eq(shape({ threshold: 0.5 }), "128:25x5");
    a.eq(shape({ threshold: 0.9, numHashes: 256 }), "256:9x28");
    a.eq(shape({ numHashes: 16 }), "16:2x8");
    a.eq(shape({ numHashes: 4096, bands: 4096, rows: 1 }), "4096:4096x1");
    a.eq(shape({ numHashes: 4096, bands: 1, rows: 4096 }), "4096:1x4096");
    a.eq(shape({ bands: 3, rows: 4 }), "128:3x4");
    for (const th of [1e-9, 0.999999]) {
        const L = new MinHashLSH({ threshold: th });
        a.ok(L.bands >= 1 && L.rows >= 1 && L.bands * L.rows <= 128, "threshold " + th);
    }
});

t.test("option errors", (a) => {
    const make = (o) => () => new MinHashLSH(o);
    for (const n of [15, 4097, 16.5, NaN, -16, Infinity]) a.throws(make({ numHashes: n }), RangeError, "numHashes " + n);
    for (const th of [0, 1, -0.5, 1.5, NaN, Infinity]) a.throws(make({ threshold: th }), RangeError, "threshold " + th);
    a.throws(make({ bands: 4 }), TypeError, "bands without rows");
    a.throws(make({ rows: 4 }), TypeError, "rows without bands");
    a.throws(make({ bands: 4, rows: 4, threshold: 0.5 }), TypeError, "bands and threshold");
    a.throws(make({ bands: 0, rows: 4 }), RangeError);
    a.throws(make({ bands: 4, rows: 0 }), RangeError);
    a.throws(make({ bands: 4097, rows: 1 }), RangeError);
    a.throws(make({ bands: 4096, rows: 4096 }), RangeError, "product over numHashes");
    a.throws(make({ numHashes: 16, bands: 17, rows: 1 }), RangeError);
    a.throws(make({ numHashes: 16, bands: 3, rows: 6 }), RangeError);
    a.throws(make({ seed: "1" }), TypeError);
    a.throws(make({ seed: -1 }), RangeError);
    a.throws(make({ band: 1 }), TypeError, "unknown key");
    for (const o of [null, 5, "x", true]) a.throws(make(o), TypeError, "options " + String(o));
    a.throws(() => MinHashLSH(), TypeError, "without new");
    const S = new Error("s");
    for (const key of ["numHashes", "threshold", "bands", "rows", "seed"])
        a.eq(a.throws(make({ get [key]() { throw S; } })), S, "getter " + key);
    a.eq(a.throws(make({ numHashes: { valueOf() { throw S; } } })), S, "valueOf");
    a.eq(a.throws(make({ threshold: { valueOf() { throw S; } } })), S, "valueOf");
    a.eq(a.throws(make(new Proxy({}, { ownKeys() { throw S; } }))), S, "Proxy ownKeys");
    a.eq(new MinHashLSH({ numHashes: { valueOf: () => 32 } }).numHashes, 32);
});

t.test("ids: numbers and bigints name the same entry; limits", (a) => {
    const L = new MinHashLSH({ numHashes: 16 });
    const sig = (v) => new Uint32Array(16).fill(v);
    L.add(0, sig(1));
    L.add(9007199254740991, sig(2));
    L.add(NOID - 1n, sig(3));
    a.ok(L.has(0n) && L.has(-0) && L.has(9007199254740991n) && L.has(NOID - 1n));
    a.throws(() => L.add(0n, sig(9)), RangeError, "bigint of a number id");
    a.eq(list(L.query(sig(1))), "0");
    a.eq(typeof L.query(sig(1))[0], "bigint");
    for (const bad of [-1, 1.5, NaN, Infinity, 9007199254740992, -1n, NOID, 2n ** 64n]) {
        a.throws(() => L.add(bad, sig(4)), RangeError, "add " + bad);
        a.eq(L.has(bad), false, "has " + bad);
        a.eq(L.remove(bad), false, "remove " + bad);
    }
    let called = false;
    const obj = { valueOf() { called = true; return 1; } };
    for (const bad of ["0", null, undefined, obj, new Number(0), true]) {
        a.throws(() => L.add(bad, sig(4)), TypeError, "add " + String(typeof bad));
        a.throws(() => L.has(bad), TypeError);
        a.throws(() => L.remove(bad), TypeError);
    }
    a.ok(!called, "valueOf is not called");
    a.eq(L.size, 3);
});

t.test("signatures: type, length, empty, views, shared and detached", (a) => {
    const L = new MinHashLSH({ numHashes: 16 });
    const sig = new Uint32Array(16).fill(5);
    for (const bad of [new Int32Array(16), arr(sig), sig.buffer, undefined, new BigUint64Array(16), new Uint8Array(16)]) {
        a.throws(() => L.add(1, bad), TypeError, "add");
        a.throws(() => L.query(bad), TypeError, "query");
        a.throws(() => L.queryMany(bad), TypeError, "queryMany");
        a.throws(() => L.addMany(new Uint32Array(1), bad), TypeError, "addMany");
    }
    for (const n of [0, 15, 17, 32]) {
        a.throws(() => L.add(1, new Uint32Array(n)), RangeError, "add " + n);
        a.throws(() => L.query(new Uint32Array(n)), RangeError, "query " + n);
    }
    a.throws(() => L.queryMany(new Uint32Array(17)), RangeError);
    const none = new Uint32Array(16).fill(EMPTY);
    a.throws(() => L.add(1, none), RangeError, "empty signature");
    a.throws(() => L.add(1, MinHash("")), RangeError);
    L.add(1, sig);
    a.eq(L.query(none).length, 0);
    a.eq(list(L.queryMany(none).offsets), "0,0");
    const partly = new Uint32Array(16).fill(EMPTY);
    partly[15] = 3;
    L.add(2, partly);
    a.eq(list(L.query(partly)), "2", "partly empty is a signature");
    const wide = new Uint32Array(48);
    wide.set(sig, 16);
    a.eq(list(L.query(wide.subarray(16, 32))), "1", "a view at an offset");
    const shared = new Uint32Array(new SharedArrayBuffer(64));
    shared.set(sig);
    a.eq(list(L.query(shared)), "1", "shared");
    L.add(3, shared);
    shared.fill(0);
    a.eq(list(L.query(sig)), "1,3", "an add keeps no reference to the signature");
    const sharedIds = new BigUint64Array(new SharedArrayBuffer(8));
    sharedIds[0] = 4n;
    shared.set(sig);
    L.addMany(sharedIds, shared);
    a.eq(list(L.query(sig)), "1,3,4");
    const gone = new Uint32Array(16);
    gone.buffer.transfer();
    a.throws(() => L.add(9, gone), TypeError, "detached add");
    a.throws(() => L.query(gone), TypeError, "detached query");
    a.throws(() => L.addMany(new Uint32Array(1), gone), TypeError, "detached addMany");
    a.eq(L.size, 4);
});

t.test("addMany is all or nothing; id arrays", (a) => {
    const L = new MinHashLSH({ numHashes: 16 });
    const rows = (...v) => { const s = new Uint32Array(v.length * 16); v.forEach((x, i) => s.fill(x, i * 16, (i + 1) * 16)); return s; };
    L.addMany(new Uint32Array([1, 2]), rows(1, 2));
    a.eq(L.size, 2);
    L.addMany(new Uint32Array(0), new Uint32Array(0));
    L.addMany(new BigUint64Array(0), new Uint32Array(0));
    a.throws(() => L.addMany(new Uint32Array([3, 3]), rows(3, 3)), RangeError, "repeated");
    a.throws(() => L.addMany(new Uint32Array([3, 1]), rows(3, 3)), RangeError, "present");
    a.throws(() => L.addMany(new Uint32Array([3, 4]), rows(3, EMPTY)), RangeError, "one empty row");
    a.throws(() => L.addMany(new BigUint64Array([3n, NOID]), rows(3, 4)), RangeError, "reserved id");
    a.throws(() => L.addMany(new Uint32Array([3, 4]), rows(3)), RangeError, "short");
    a.throws(() => L.addMany(new Uint32Array([3]), rows(3, 4)), RangeError, "long");
    a.throws(() => L.addMany(new Uint32Array([3]), new Uint32Array(17)), RangeError);
    for (const bad of [[3], new Int32Array([3]), new Float64Array([3]), 3, undefined]) a.throws(() => L.addMany(bad, rows(3)), TypeError);
    a.eq(L.size, 2, "nothing was added by a failed call");
    a.ok(!L.has(3) && !L.has(4));
    a.eq(L.query(rows(3)).length, 0);
    const big = 70000, ids = new Uint32Array(big), sigs = new Uint32Array(big * 16);
    for (let i = 0; i < big; i++) { ids[i] = 10 + i; sigs.fill(1000 + i, i * 16, (i + 1) * 16); }
    L.addMany(ids, sigs);
    a.eq(L.size, big + 2);
    a.eq(list(L.query(rows(1000 + big - 1))), String(10 + big - 1));
    const all = L.queryMany(sigs);
    a.ok(all.offsets.length === big + 1 && all.ids.length === big && all.ids.every((v, i) => v === BigInt(10 + i)), "queryMany of every row");
});

t.test("MinHash signatures: near texts are candidates, unrelated ones are not", (a) => {
    const texts = [
        "the quick brown fox jumps over the lazy dog by the old river bank near the stone bridge in the early morning light",
        "the quick brown fox jumps over the lazy dog by the old river bank near the stone bridge in the early evening light",
        "a database index maps each key to the rows holding it so that a lookup need not read the whole table from disk",
    ];
    const L = new MinHashLSH({ threshold: 0.5 });
    L.addMany(new Uint32Array([0, 1, 2]), MinHashBatch(texts));
    a.eq(list(L.query(MinHash(texts[0]))), "0,1");
    a.eq(list(L.query(MinHash(texts[2]))), "2");
});

t.test("candidate rate follows 1-(1-J^rows)^bands", (a) => {
    const set = (common, own) => {
        const h = new BigUint64Array(common.length + own);
        h.set(common);
        const w = new Uint32Array(h.buffer);
        for (let i = common.length * 2; i < w.length; i++) { seed ^= seed << 13; seed >>>= 0; seed ^= seed >>> 17; seed ^= seed << 5; seed >>>= 0; w[i] = seed; }
        return h;
    };
    for (const m of [40, 1000]) {
        for (const J of [0.5, 0.8, 0.9]) {
            const I = Math.round((2 * m * J) / (1 + J)), real = I / (2 * m - I), pairs = 400;
            const L = new MinHashLSH(), probes = [];
            for (let p = 0; p < pairs; p++) {
                const common = set(new BigUint64Array(0), I);
                L.add(p, MinHashOfHashes(set(common, m - I)));
                probes.push(MinHashOfHashes(set(common, m - I)));
            }
            let hit = 0;
            for (let p = 0; p < pairs; p++) hit += L.query(probes[p]).includes(BigInt(p)) ? 1 : 0;
            const want = 1 - (1 - real ** L.rows) ** L.bands;
            a.ok(Math.abs(hit / pairs - want) < 0.08, "m=" + m + " J=" + real.toFixed(3) + ": " + hit / pairs + " vs " + want.toFixed(3));
        }
    }
});

t.test("close, dispose, subclass, wrong receiver", (a) => {
    const L = new MinHashLSH({ numHashes: 16 });
    const sig = new Uint32Array(16);
    L.add(1, sig);
    a.eq(L.closed, false);
    L.close();
    L.close();
    L.dispose();
    a.eq(L.closed, true);
    for (const f of [() => L.add(2, sig), () => L.addMany(new Uint32Array(0), new Uint32Array(0)), () => L.query(sig), () => L.queryMany(sig),
        () => L.has(1), () => L.remove(1), () => L.size, () => L.bands, () => L.rows, () => L.numHashes])
        a.throws(f, TypeError, "closed " + f);
    const M = new MinHashLSH({ numHashes: 16 });
    M[Symbol.dispose]();
    a.ok(M.closed);
    class Sub extends MinHashLSH { twice(id, s) { this.add(id, s); this.add(id + 1, s); } }
    const s = new Sub({ numHashes: 16 });
    s.twice(1, sig);
    a.ok(s instanceof Sub && s instanceof MinHashLSH && s.size === 2);
    for (const name of ["add", "addMany", "query", "queryMany", "has", "remove"])
        a.throws(() => MinHashLSH.prototype[name].call({}, 1, sig), TypeError, name + " on a plain object");
});

t.test("the native memory limit covers the index", (a) => {
    const dir = file.makeTempDir("nlp-lsh-");
    const child = dir + "/c.mjs";
    file.writeFile(child, `
import { MinHashLSH } from "dyna:nlp";
import { setNativeMemoryLimit } from "dyna:sys";
const L = new MinHashLSH({ numHashes: 64, bands: 16, rows: 4 });
setNativeMemoryLimit(1 << 20);
let n = 0, said = "";
const s = new Uint32Array(64);
try { for (; n < 200000; n++) { s.fill(n); L.add(n, s); } } catch (e) { said = /out of memory/.test(e.message) ? "oom" : e.message; }
s.fill(0);
let rest = L.size === n && !L.has(n) && L.query(s).length === 1;
s.fill(n);
rest = rest && L.query(s).length === 0;
for (let i = 0; i < n; i++) rest = rest && L.remove(i);
s.fill(5);
L.add(5, s);
print([said, n > 100 && n < 20000, rest, L.size].join(","));
`);
    const r = Exec(args()[0], ["-m", child], { timeoutMs: 60000 });
    a.eq(r.code, 0, String(r.stderr));
    a.eq(String(r.stdout).trim(), "oom,true,true,1");
    file.removeAll(dir);
});

t.test("a worker writing a shared signature cannot corrupt the index", (a) => {
    const bytes = new SharedArrayBuffer(4096), sigBuf = new SharedArrayBuffer(4096 * 4), flag = new SharedArrayBuffer(4);
    const sigs = new Uint32Array(sigBuf), f = new Int32Array(flag);
    const w = new Worker("tests/nlp/shared_writer_worker.js");
    w.postMessage({ bytes, ids: sigBuf, flag });
    const t0 = Date.now();
    while (Atomics.load(f, 0) === 0 && Date.now() - t0 < 5000);
    a.eq(Atomics.load(f, 0), 1, "the writer started");
    const L = new MinHashLSH({ numHashes: 16 }), n = sigs.length / 16, ids = new Uint32Array(n);
    for (let i = 0; i < n; i++) ids[i] = i;
    const t1 = Date.now();
    let rounds = 0, sound = true;
    while (Date.now() - t1 < 700) {
        L.addMany(ids, sigs);
        L.add(n, sigs.subarray(0, 16));
        L.query(sigs.subarray(16, 32));
        L.queryMany(sigs.subarray(0, 64));
        for (let i = 0; i <= n; i++) sound = L.remove(i) && sound;
        sound = sound && L.size === 0;
        rounds++;
    }
    Atomics.store(f, 0, 2);
    w.onmessage = null;
    a.ok(sound && rounds > 0, "every round added and removed all entries");
});

await t.run();

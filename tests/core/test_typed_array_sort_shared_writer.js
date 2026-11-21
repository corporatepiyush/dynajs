// covers: c:src/builtins/builtin-typed-array.c
// TypedArray.prototype.sort and toSorted on a SharedArrayBuffer another thread keeps rewriting (23.2.3.29: the values are read, sorted privately
// and written back), for every element kind, both sides of the radix thresholds, growable buffers and offset views. Without a writer the result
// equals a plain sort. Red under: sorting the shared memory in place (ASan heap overflow, or a crash).
import { suite } from "../lib/kit.js";

const t = suite("typed-array-sort-shared");
const KINDS = [Int8Array, Uint8Array, Uint8ClampedArray, Int16Array, Uint16Array, Int32Array, Uint32Array, BigInt64Array, BigUint64Array,
    Float16Array, Float32Array, Float64Array];
const SIZES = [2, 40, 63, 64, 127, 128, 511, 512, 5000];

let seed = 7;
const rnd = () => { seed ^= seed << 13; seed >>>= 0; seed ^= seed >>> 17; seed ^= seed << 5; seed >>>= 0; return seed; };

t.test("without a writer a shared array sorts like a plain one", (a) => {
    for (const K of KINDS) {
        for (const n of SIZES) {
            const bytes = K.BYTES_PER_ELEMENT;
            const shared = new K(new SharedArrayBuffer((n + 6) * bytes), 3 * bytes, n);
            const whole = new Uint8Array(shared.buffer);
            for (let i = 0; i < whole.length; i++) whole[i] = rnd();
            const before = whole.slice();
            const plain = new K(shared.slice().buffer);
            const sorted = shared.toSorted();
            a.eq(String(shared.sort()), String(plain.sort()), K.name + " " + n);
            a.eq(String(sorted), String(plain), K.name + " toSorted " + n);
            a.eq(String(whole.subarray(0, 3 * bytes)), String(before.subarray(0, 3 * bytes)), K.name + " bytes before the view");
            a.eq(String(whole.subarray((n + 3) * bytes)), String(before.subarray((n + 3) * bytes)), K.name + " bytes after the view");
        }
    }
});

t.test("growable shared buffers: tracking views sort their current length", (a) => {
    const g = new SharedArrayBuffer(4000, { maxByteLength: 8000 });
    const v = new Int32Array(g);
    for (let i = 0; i < v.length; i++) v[i] = rnd() | 0;
    g.grow(6000);
    const plain = Int32Array.from(v);
    a.eq(String(v.sort()), String(plain.sort()));
    a.eq(v.length, 1500);
});

t.test("a writer racing the sort cannot corrupt memory", (a) => {
    const sab = new SharedArrayBuffer(5000 * 8), flag = new SharedArrayBuffer(4), f = new Int32Array(flag);
    const w = new Worker("tests/core/ta_sort_writer_worker.js");
    w.postMessage({ words: sab, flag });
    const t0 = Date.now();
    while (Atomics.load(f, 0) === 0 && Date.now() - t0 < 20000);
    a.eq(Atomics.load(f, 0), 1, "the writer started");
    const views = [];
    for (const K of KINDS) for (const n of SIZES) views.push(new K(sab, 0, n));
    const t1 = Date.now();
    let rounds = 0, ok = true;
    while (Date.now() - t1 < 2500) {
        for (const v of views) {
            ok = v.sort() === v && ok;
            ok = v.toSorted().length === v.length && ok;
        }
        new Float64Array(sab).sort();
        new Uint32Array(sab).sort((x, y) => (x > y) - (x < y));
        rounds++;
    }
    Atomics.store(f, 0, 2);
    w.onmessage = null;
    a.ok(ok && rounds > 0, "every sort returned");
});

await t.run();

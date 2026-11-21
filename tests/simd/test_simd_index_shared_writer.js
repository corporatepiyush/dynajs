// covers: c:src/modules/simd/simd-module.c
// Index arrays in a SharedArrayBuffer are validated and used from one private copy, so a
// racing writer cannot move an index out of range between the check and the access.
// Mutant: make simd_stable_i32 return without copying (segfault, or ASan red).
import * as simd from "dyna:simd";
import { suite } from "../lib/kit.js";

const t = suite("simd-index-shared-writer");
const N = 1 << 15;

async function race(a, call) {
    const sab = new SharedArrayBuffer(N * 4), flag = new SharedArrayBuffer(4), f = new Int32Array(flag);
    const w = new Worker("tests/simd/index_writer_worker.js");
    w.postMessage({ idx: sab, flag });
    while (Atomics.load(f, 0) === 0) await new Promise((r) => setTimeout(r, 1));
    const idx = new Int32Array(sab);
    let ok = 0, refused = 0;
    for (const end = Date.now() + 300; Date.now() < end;) {
        try { call(idx); ok++; }
        catch (e) { if (!(e instanceof RangeError)) throw e; refused++; }
    }
    Atomics.store(f, 0, 2);
    w.onmessage = null;
    a.ok(ok + refused > 0, "calls finished");
}

for (const [T, pre] of [[Float32Array, ""], [Float64Array, "f64"]]) {
    const name = (s) => pre ? pre + s[0].toUpperCase() + s.slice(1) : s;
    const x = new T(N).fill(1), y = new T(N);
    t.test(name("gather"), (a) => race(a, (idx) => simd[name("gather")](y, x, idx)));
    t.test(name("scatterAdd"), (a) => race(a, (idx) => simd[name("scatterAdd")](y, idx, x)));
    t.test(name("gatherAdd"), (a) => race(a, (idx) => simd[name("gatherAdd")](y, x, idx)));
    t.test(name("spmv") + " columns", (a) => {
        const rp = new Int32Array(N + 1);
        for (let i = 0; i <= N; i++) rp[i] = i;
        return race(a, (col) => simd[name("spmv")](y, x, col, rp, x));
    });
    t.test(name("spmv") + " rowPointers", (a) => {
        const col = new Int32Array(N);
        return race(a, (idx) => {
            const rp = idx.subarray(0, 2);
            simd[name("spmv")](new T(1), new T(0), new Int32Array(0), rp, x);
        });
    });
}

t.test("shared indices give the same result as private ones", (a) => {
    const src = Float32Array.from({ length: 64 }, (_, i) => i + 1);
    const plain = Int32Array.from({ length: 64 }, (_, i) => (i * 7) % 64);
    const shared = new Int32Array(new SharedArrayBuffer(256));
    shared.set(plain);
    for (const fn of ["gather", "gatherAdd"]) {
        a.eq(simd[fn](new Float32Array(64), src, shared).join(), simd[fn](new Float32Array(64), src, plain).join(), fn);
    }
    a.eq(simd.scatterAdd(new Float32Array(64), shared, src).join(), simd.scatterAdd(new Float32Array(64), plain, src).join(), "scatterAdd");
    const rp = new Int32Array(new SharedArrayBuffer(65 * 4));
    for (let i = 0; i <= 64; i++) rp[i] = i;
    a.eq(simd.spmv(new Float32Array(64), src, shared, rp, src).join(),
        simd.spmv(new Float32Array(64), src, plain, rp.slice(), src).join(), "spmv");
    const empty = new Int32Array(new SharedArrayBuffer(0));
    a.eq(simd.gather(new Float32Array(0), src, empty).length, 0, "empty");
});

await t.run();

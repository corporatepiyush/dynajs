// covers: contract dyna:nn.matmul c:src/modules/nn/nn-module.c c:src/core/tensork/tensork-gemm.c -- matmul, matmulInto and in-flight rules
// flags: --test-hooks
// ORACLE: a double-precision triple loop over the exact values the tensors hold (f16/bf16/quantized inputs are widened first),
// tolerance 4 * K * 2^-24 * sum|a||b|. Sizes straddle the offload threshold (about 4 MFLOP) so both the inline fiber and the
// pool path run, and the thread count must not change a single bit of the result.
import { suite } from "../lib/kit.js";
import { Tensor, matmul, matmulInto, quantize, dequantize, kernel } from "dyna:nn";

const t = suite("test_nn_matmul");
let seed = 12345;
const rnd = () => ((seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0) / 2 ** 32) * 2 - 1;
const fill = (n) => Float32Array.from({ length: n }, rnd);

function ref(A, B, m, n, k, ta, tb, alpha = 1, beta = 0, C0 = null) {
    const out = new Float64Array(m * n), mag = new Float64Array(m * n);
    for (let i = 0; i < m; i++)
        for (let j = 0; j < n; j++) {
            let s = 0, ab = 0;
            for (let p = 0; p < k; p++) {
                const x = A[ta ? p * m + i : i * k + p], y = B[tb ? j * k + p : p * n + j];
                s += x * y;
                ab += Math.abs(x * y);
            }
            out[i * n + j] = alpha * s + (beta === 0 ? 0 : beta * C0[i * n + j]);
            mag[i * n + j] = Math.abs(alpha) * ab + Math.abs(beta) * (beta === 0 ? 0 : Math.abs(C0[i * n + j]));
        }
    return { out, mag };
}

function close(a, got, r, k, label) {
    let bad = 0, first = "";
    for (let i = 0; i < got.length; i++) {
        const tol = 4 * (k + 8) * 2 ** -24 * r.mag[i] + 1e-30;
        if (!(Math.abs(got[i] - r.out[i]) <= tol)) {
            bad++;
            if (!first) first = i + ": got " + got[i] + " want " + r.out[i] + " tol " + tol;
        }
    }
    a.ok(bad === 0, label + ": " + bad + " elements out of tolerance, first " + first);
}

t.test("kernel tier is named", (a) => {
    a.match(kernel(), /^(scalar|neon|neon\+dotprod|avx2|avx2\+vnni|avx512)$/);
});

t.test("f32 matmul, all four transposes, odd shapes", async (a) => {
    for (const [m, n, k] of [[1, 1, 1], [1, 7, 5], [3, 5, 2], [13, 17, 19], [64, 33, 65], [130, 9, 257]]) {
        const A = fill(m * k), B = fill(n * k);
        for (const ta of [false, true])
            for (const tb of [false, true]) {
                const ta_ = Tensor.from(A, ta ? [k, m] : [m, k]), tb_ = Tensor.from(B, tb ? [n, k] : [k, n]);
                const c = await matmul(ta_, tb_, { transA: ta, transB: tb });
                a.deep(c.shape, [m, n]);
                a.eq(c.dtype, "f32");
                close(a, c.toFloat32Array(), ref(A, B, m, n, k, ta, tb), k, "m" + m + " n" + n + " k" + k + " ta" + ta + " tb" + tb);
            }
    }
    const c = await matmul(Tensor.from(fill(6), [2, 3]), Tensor.from(fill(12), [4, 3]));
    a.deep(c.shape, [2, 4], "transB defaults to true");
});

t.test("empty dimensions", async (a) => {
    a.deep((await matmul(new Tensor([0, 4]), new Tensor([3, 4]))).shape, [0, 3]);
    a.deep((await matmul(new Tensor([2, 4]), new Tensor([0, 4]))).shape, [2, 0]);
    const z = await matmul(Tensor.from(fill(6), [2, 3]), new Tensor([4, 3]));
    a.ok(z.toFloat32Array().every((v) => v === 0));
    const k0 = await matmul(new Tensor([2, 0]), new Tensor([3, 0]));
    a.deep(Array.from(k0.toFloat32Array()), [0, 0, 0, 0, 0, 0], "K = 0 gives zeros");
});

t.test("f16 and bf16 operands", async (a) => {
    const m = 19, n = 23, k = 70;
    const A = fill(m * k), B = fill(n * k);
    for (const [da, db] of [["f16", "f16"], ["bf16", "f32"], ["f32", "bf16"], ["bf16", "f16"]]) {
        const ta = Tensor.from(A, [m, k], da), tb = Tensor.from(B, [n, k], db);
        const c = await matmul(ta, tb);
        close(a, c.toFloat32Array(), ref(ta.toFloat32Array(), tb.toFloat32Array(), m, n, k, false, true), k, da + "x" + db);
    }
});

t.test("quantized weights", async (a) => {
    const m = 5, n = 41, k = 96;
    const A = fill(m * k), W = fill(n * k);
    for (const fmt of ["q8_0", "q4_0"]) {
        const wq = await quantize(Tensor.from(W, [n, k]), fmt);
        const wd = (await dequantize(wq)).toFloat32Array();
        const aq = await quantize(Tensor.from(A, [m, k]), "q8_0");
        const ad = (await dequantize(aq)).toFloat32Array();
        const c = await matmul(Tensor.from(A, [m, k]), wq);
        const r = ref(ad, wd, m, n, k, false, true);
        for (let i = 0; i < r.mag.length; i++) r.mag[i] *= 64;
        close(a, c.toFloat32Array(), r, k, fmt + " against the dequantized weights and the q8_0 activations");
        const exact = ref(A, wd, m, n, k, false, true);
        let worst = 0, scale = 0;
        for (let i = 0; i < exact.out.length; i++) {
            worst = Math.max(worst, Math.abs(c.toFloat32Array()[i] - exact.out[i]));
            scale = Math.max(scale, exact.mag[i]);
        }
        a.ok(worst <= 0.02 * scale, fmt + " activation quantization error " + worst + " vs magnitude " + scale);
    }
    const wq = await quantize(Tensor.from(W, [n, k]), "q8_0");
    await a.rejects(matmul(Tensor.from(A, [m, k]), wq, { transB: false }), TypeError, "quantized b needs transB");
    await a.rejects(matmul(Tensor.from(A, [m, k], "f16"), wq), TypeError, "quantized b needs f32 a");
    await a.rejects(matmul(wq, wq), TypeError, "quantized a");
    await a.rejects(matmul(Tensor.from(A, [m, 96]), await quantize(Tensor.from(W.subarray(0, 41 * 64), [41, 64]), "q8_0")), RangeError, "K mismatch");
});

t.test("big products take the pool and are bit-identical at any thread count", async (a) => {
    const m = 200, n = 190, k = 300;
    const A = Tensor.from(fill(m * k), [m, k]), B = Tensor.from(fill(n * k), [n, k]);
    const one = (await matmul(A, B, { threads: 1 })).toBytes();
    for (const threads of [2, 3, 8, 256, undefined]) {
        const c = await matmul(A, B, threads === undefined ? undefined : { threads });
        a.deep(Array.from(c.toBytes()), Array.from(one), "threads " + threads);
    }
    close(a, (await matmul(A, B)).toFloat32Array(), ref(A.toFloat32Array(), B.toFloat32Array(), m, n, k, false, true), k, "big");
    const p = matmul(A, B);
    a.ok(p instanceof Promise);
    let settled = false;
    p.then(() => { settled = true; });
    a.eq(settled, false, "the result is delivered asynchronously");
    await p;
});

t.test("matmulInto: alpha, beta, reuse and shape checks", async (a) => {
    const m = 17, n = 29, k = 40;
    const A = fill(m * k), B = fill(n * k), C0 = fill(m * n);
    const out = Tensor.from(C0, [m, n]);
    const ta = Tensor.from(A, [m, k]), tb = Tensor.from(B, [n, k]);
    const r = await matmulInto(out, ta, tb, { alpha: 0.5, beta: -2 });
    a.ok(r === out, "resolves to out");
    close(a, out.toFloat32Array(), ref(A, B, m, n, k, false, true, 0.5, -2, C0), k, "alpha beta");
    await matmulInto(out, ta, tb);
    close(a, out.toFloat32Array(), ref(A, B, m, n, k, false, true), k, "defaults overwrite out");
    const nan = Tensor.from(new Float32Array(m * n).fill(NaN), [m, n]);
    await matmulInto(nan, ta, tb, { beta: 0 });
    a.ok(nan.toFloat32Array().every(Number.isFinite), "beta 0 never reads out");
    await matmulInto(nan, ta, tb, { alpha: 0 });
    a.ok(nan.toFloat32Array().every((v) => v === 0), "alpha 0 never reads a or b");
    await a.rejects(matmulInto(new Tensor([m, n + 1]), ta, tb), RangeError, "out shape");
    await a.rejects(matmulInto(new Tensor([m, n], "f16"), ta, tb), RangeError, "out dtype");
    await a.rejects(matmulInto(new Tensor([m * n]), ta, tb), RangeError, "out rank");
    await a.rejects(matmulInto(ta, ta, tb), TypeError, "out aliases a");
    await a.rejects(matmulInto(tb, ta, tb), TypeError, "out aliases b");
    await a.rejects(matmulInto(out, ta), TypeError, "missing b");
    await a.rejects(matmulInto(), TypeError);
    await a.rejects(matmulInto({}, ta, tb), TypeError);
});

t.test("argument errors reject, never throw", async (a) => {
    const x = Tensor.from(fill(6), [2, 3]), y = Tensor.from(fill(12), [4, 3]);
    const cases = [
        [() => matmul(), TypeError], [() => matmul(x), TypeError], [() => matmul(x, 5), TypeError], [() => matmul({}, y), TypeError],
        [() => matmul(new Tensor([6]), y), RangeError], [() => matmul(new Tensor([2, 3, 1]), y), RangeError],
        [() => matmul(x, new Tensor([4, 3], "i8")), TypeError], [() => matmul(new Tensor([2, 3], "i8"), y), TypeError],
        [() => matmul(x, new Tensor([4, 4])), RangeError], [() => matmul(x, y, { nope: 1 }), TypeError], [() => matmul(x, y, 5), TypeError],
        [() => matmul(x, y, () => 1), TypeError], [() => matmul(x, y, { transB: 1 }), TypeError], [() => matmul(x, y, { alpha: "1" }), TypeError],
        [() => matmul(x, y, { alpha: { valueOf() { throw new Error("must not run"); } } }), TypeError], [() => matmul(x, y, { threads: 0 }), RangeError],
        [() => matmul(x, y, { threads: 257 }), RangeError], [() => matmul(x, y, { threads: 1.5 }), RangeError], [() => matmul(x, y, { threads: "2" }), TypeError],
        [() => matmul(x, y, { threads: NaN }), RangeError], [() => matmul(x, y, { beta: 1 }), TypeError],
        [() => matmul(x, y, { get alpha() { throw new RangeError("getter"); } }), RangeError],
        [() => matmul(x, y, new Proxy({}, { ownKeys() { throw new URIError("proxy"); } })), URIError],
    ];
    for (const [fn, E] of cases) {
        let p;
        try { p = fn(); } catch (e) { a.ok(false, "threw synchronously: " + e); continue; }
        a.ok(p instanceof Promise, "a Promise");
        await a.rejects(p, E, String(fn).slice(0, 70));
    }
    a.deep(Array.from((await matmul(x, y, { alpha: NaN })).toFloat32Array()).map(Number.isNaN), new Array(8).fill(true), "alpha NaN propagates");
    const closed = new Tensor([2, 3]);
    closed.close();
    await a.rejects(matmul(closed, y), TypeError, "closed tensor");
});

t.test("in-flight rules: busy tensors, close, reads, GC", async (a) => {
    const m = 256, n = 256, k = 256;
    const A = Tensor.from(fill(m * k), [m, k]), B = Tensor.from(fill(n * k), [n, k]), out = new Tensor([m, n]);
    const p = matmulInto(out, A, B);
    a.throws(() => out.toFloat32Array(), TypeError, "reading out while it is written");
    a.throws(() => out.toBytes(), TypeError);
    a.throws(() => A.close(), TypeError, "closing an input in flight");
    a.throws(() => out.close(), TypeError, "closing out in flight");
    await a.rejects(matmulInto(out, A, B), TypeError, "out busy");
    await a.rejects(matmulInto(new Tensor([m, n]), out, B), TypeError, "reading a tensor that is being written");
    await a.rejects(quantize(out, "q8_0"), TypeError);
    await a.rejects(matmulInto(B, Tensor.from(fill(m * k), [m, k]), Tensor.from(fill(n * k), [n, k])), TypeError, "out is read by an in-flight call");
    const q = matmul(A, B);
    a.ok(A.toFloat32Array().length === m * k, "an input may be read while others read it");
    gc();
    await p;
    const q2 = await q;
    a.eq(q2.size, m * n);
    a.eq(out.toFloat32Array().length, m * n, "readable again once settled");
    A.close();
    B.close();
    out.close();
    let tmp = matmul(Tensor.from(fill(m * k), [m, k]), Tensor.from(fill(n * k), [n, k]));
    gc();
    const r = await tmp;
    tmp = null;
    gc();
    a.eq(r.size, m * n, "operands collected while the call was pending");
});

t.test("big products leave the loop thread, small ones settle inline", async (a) => {
    const big = [new Tensor([256, 256]), new Tensor([256, 256])], small = [new Tensor([4, 4]), new Tensor([4, 4])];
    const pb = matmul(big[0], big[1]);
    const rb = await Promise.race([pb, Promise.resolve("marker")]);
    a.eq(rb, "marker", "the 33 MFLOP product is still pending when matmul returns");
    await pb;
    const ps = matmul(small[0], small[1]);
    const rs = await Promise.race([ps, Promise.resolve("marker")]);
    a.ok(rs instanceof Tensor, "the tiny product has already settled");
});

t.test("many calls in flight settle in any order", async (a) => {
    const A = Tensor.from(fill(64 * 64), [64, 64]), B = Tensor.from(fill(64 * 64), [64, 64]);
    const want = (await matmul(A, B)).toBytes();
    const ps = [];
    for (let i = 0; i < 40; i++) ps.push(matmul(A, B, { threads: 1 + (i % 4) }));
    for (const r of await Promise.all(ps)) a.deep(Array.from(r.toBytes()), Array.from(want));
});

t.test("a getter in opts cannot close a tensor the call already took", async (a) => {
    const x = new Tensor([64, 64]), y = new Tensor([64, 64]), out = new Tensor([64, 64]);
    await a.rejects(matmul(x, y, { get threads() { x.close(); return 1; } }), TypeError, "a");
    await a.rejects(matmul(x, y, { get threads() { y.close(); return 1; } }), TypeError, "b");
    await a.rejects(matmulInto(out, x, y, { get beta() { x.close(); return 0; } }), TypeError, "matmulInto input");
    a.eq(x.closed, false);
    a.eq(y.closed, false);
    a.eq((await matmul(x, y)).size, 4096, "still usable");
    x.close();
    y.close();
    out.close();
});

await t.run();

// covers: contract dyna:simd.gemm dyna:simd.gemv dyna:simd.gemvT c:src/modules/simd/simd-module.c c:src/modules/simd/simd-linalg.c c:src/core/tensork/tensork-gemm.c -- the single GEMM core (tensork) behind dyna:simd
// ORACLE: a double-precision loop; tolerance 4 * K * 2^-24 * sum|a||b|. Covers the alpha form of gemv (7 arguments), beta 0 over NaN,
// beta over existing values, sizes on both sides of the pack/tile edges (1, primes, 63..65, 129, 300) and the K slab (513).
import { suite } from "../lib/kit.js";
import { gemm, gemv, gemvT } from "dyna:simd";

const t = suite("test_simd_gemm_tensork");
let seed = 99;
const rnd = () => ((seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0) / 2 ** 32) * 2 - 1;
const fill = (n) => Float32Array.from({ length: n }, rnd);

function close(a, got, want, mag, k, label) {
    let bad = 0, first = "";
    for (let i = 0; i < got.length; i++) {
        const tol = 4 * (k + 8) * 2 ** -24 * mag[i] + 1e-30;
        if (!(Math.abs(got[i] - want[i]) <= tol)) { bad++; if (!first) first = i + ": got " + got[i] + " want " + want[i]; }
    }
    a.ok(bad === 0, label + ": " + bad + " out of tolerance " + first);
}

t.test("gemm alpha and beta over many shapes", (a) => {
    for (const [m, n, k] of [[1, 1, 1], [1, 7, 3], [5, 3, 1], [13, 17, 19], [63, 65, 64], [64, 64, 513], [129, 7, 300], [3, 300, 5], [300, 2, 9]]) {
        for (const [alpha, beta] of [[1, 0], [0.5, -2], [-1.5, 1]]) {
            const A = fill(m * k), B = fill(k * n), C0 = fill(m * n);
            const C = beta === 0 ? new Float32Array(m * n).fill(NaN) : C0.slice();
            gemm(C, A, B, m, n, k, alpha, beta);
            const want = new Float64Array(m * n), mag = new Float64Array(m * n);
            for (let i = 0; i < m; i++) for (let j = 0; j < n; j++) {
                let s = 0, ab = 0;
                for (let p = 0; p < k; p++) { s += A[i * k + p] * B[p * n + j]; ab += Math.abs(A[i * k + p] * B[p * n + j]); }
                want[i * n + j] = alpha * s + (beta === 0 ? 0 : beta * C0[i * n + j]);
                mag[i * n + j] = Math.abs(alpha) * ab + (beta === 0 ? 0 : Math.abs(beta * C0[i * n + j]));
            }
            close(a, C, want, mag, k, "gemm " + m + "x" + n + "x" + k + " a" + alpha + " b" + beta);
        }
    }
});

t.test("gemv alpha form and beta forms, gemvT", (a) => {
    for (const [m, n] of [[1, 1], [3, 5], [17, 33], [64, 65], [257, 31], [31, 4100], [4100, 3]]) {
        const A = fill(m * n), x = fill(n), xt = fill(m), y0 = fill(m), yt0 = fill(n);
        for (const [alpha, beta] of [[2, 0], [2, 0.5], [-1, 1]]) {
            const y = beta === 0 ? new Float32Array(m).fill(NaN) : y0.slice();
            gemv(y, A, x, m, n, alpha, beta);
            const want = new Float64Array(m), mag = new Float64Array(m);
            for (let i = 0; i < m; i++) { let s = 0, ab = 0; for (let j = 0; j < n; j++) { s += A[i * n + j] * x[j]; ab += Math.abs(A[i * n + j] * x[j]); } want[i] = alpha * s + (beta === 0 ? 0 : beta * y0[i]); mag[i] = Math.abs(alpha) * ab + Math.abs(beta * y0[i]); }
            close(a, y, want, mag, n, "gemv alpha " + m + "x" + n + " a" + alpha + " b" + beta);
        }
        for (const beta of [0, 0.5]) {
            const y = beta === 0 ? new Float32Array(m).fill(NaN) : y0.slice();
            gemv(y, A, x, m, n, beta);
            const want = new Float64Array(m), mag = new Float64Array(m);
            for (let i = 0; i < m; i++) { let s = 0, ab = 0; for (let j = 0; j < n; j++) { s += A[i * n + j] * x[j]; ab += Math.abs(A[i * n + j] * x[j]); } want[i] = s + (beta === 0 ? 0 : beta * y0[i]); mag[i] = ab + Math.abs(beta * y0[i]); }
            close(a, y, want, mag, n, "gemv " + m + "x" + n + " b" + beta);
            const yt = beta === 0 ? new Float32Array(n).fill(NaN) : yt0.slice();
            gemvT(yt, A, xt, m, n, beta);
            const wt = new Float64Array(n), mt = new Float64Array(n);
            for (let j = 0; j < n; j++) { let s = 0, ab = 0; for (let i = 0; i < m; i++) { s += A[i * n + j] * xt[i]; ab += Math.abs(A[i * n + j] * xt[i]); } wt[j] = s + (beta === 0 ? 0 : beta * yt0[j]); mt[j] = ab + Math.abs(beta * yt0[j]); }
            close(a, yt, wt, mt, m, "gemvT " + m + "x" + n + " b" + beta);
        }
    }
});

t.test("gemm alpha 0 keeps IEEE semantics: a non-finite operand still gives NaN", (a) => {
    const m = 3, n = 4, k = 5;
    const A = fill(m * k), B = fill(k * n), C0 = fill(m * n);
    let C = C0.slice();
    gemm(C, A, B, m, n, k, 0, 0.5);
    a.deep(Array.from(C), Array.from(C0, (v) => Math.fround(0.5 * v)), "finite operands: beta * c only");
    A[1 * k + 2] = NaN;
    C = C0.slice();
    gemm(C, A, B, m, n, k, 0, 0.5);
    for (let i = 0; i < m; i++) for (let j = 0; j < n; j++) a.eq(Number.isNaN(C[i * n + j]), i === 1, "row " + i + " col " + j);
    B[3 * n + 1] = Infinity;
    C = C0.slice();
    gemm(C, A, B, m, n, k, 0, 0);
    for (let i = 0; i < m; i++) for (let j = 0; j < n; j++) a.eq(Number.isNaN(C[i * n + j]), i === 1 || j === 1, "inf in b: row " + i + " col " + j);
});

await t.run();

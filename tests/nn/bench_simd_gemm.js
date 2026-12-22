// tests/nn/bench_simd_gemm.js -- dyna:simd gemm / gemv / gemvT GFLOP/s by size and BERT shape, plus the peak RSS of the run.
// Run it with two engines to compare (before/after): ./dynajs tests/nn/bench_simd_gemm.js [sq|bert|vec] ; wrap in /usr/bin/time -l for RSS.
import * as simd from "dyna:simd";

const mode = (globalThis.scriptArgs && scriptArgs[1]) || "all";
const now = () => (typeof performance === "object" ? performance.now() : Date.now());
const rnd = (n) => { const a = new Float32Array(n); let s = 1; for (let i = 0; i < n; i++) { s = (Math.imul(s, 1664525) + 1013904223) >>> 0; a[i] = s / 2 ** 31 - 1; } return a; };

function gemmRow(tag, m, n, k) {
    const a = rnd(m * k), b = rnd(k * n), c = new Float32Array(m * n);
    const flops = 2 * m * n * k, reps = flops > 1e10 ? 3 : flops > 1e8 ? 8 : flops > 1e6 ? 40 : 400;
    let best = Infinity;
    simd.gemm(c, a, b, m, n, k, 1, 0);
    for (let r = 0; r < 5; r++) {
        const t0 = now();
        for (let i = 0; i < Math.max(1, reps / 5 | 0); i++) simd.gemm(c, a, b, m, n, k, 1, 0);
        best = Math.min(best, (now() - t0) / Math.max(1, reps / 5 | 0));
    }
    console.log(tag.padEnd(5), String(m).padStart(5), String(n).padStart(5), String(k).padStart(5), "gemm", (flops / best / 1e6).toFixed(1).padStart(8), "GFLOP/s", best.toFixed(3), "ms");
}

function gemvRow(n) {
    const a = rnd(n * n), x = rnd(n), y = new Float32Array(n);
    const flops = 2 * n * n, reps = Math.max(3, Math.min(2000, 4e7 / flops | 0));
    for (const [name, f] of [["gemv", () => simd.gemv(y, a, x, n, n, 0)], ["gemvT", () => simd.gemvT(y, a, x, n, n, 0)]]) {
        let best = Infinity;
        f();
        for (let r = 0; r < 5; r++) {
            const t0 = now();
            for (let i = 0; i < reps; i++) f();
            best = Math.min(best, (now() - t0) / reps);
        }
        console.log("vec  ", String(n).padStart(5), String(n).padStart(5), "     ", name.padEnd(5), (flops / best / 1e6).toFixed(2).padStart(8), "GFLOP/s", (best * 1000).toFixed(2), "us");
    }
}

if (mode === "all" || mode === "sq") for (const n of [8, 16, 32, 64, 128, 256, 512, 1024, 2048]) gemmRow("sq", n, n, n);
if (mode === "all" || mode === "bert") for (const [m, n, k] of [[128, 384, 384], [512, 384, 384], [128, 1536, 384], [512, 1536, 384], [128, 384, 1536], [512, 3072, 768]]) gemmRow("bert", m, n, k);
if (mode === "all" || mode === "vec") for (const n of [64, 256, 1024, 4096]) gemvRow(n);

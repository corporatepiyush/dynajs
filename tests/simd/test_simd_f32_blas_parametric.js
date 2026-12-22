// covers: contract dyna:simd.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as S from "dyna:simd";

const t = suite("simd-f32-blas-parametric");
const tr = createTracker("simd-f32");

t.test("F32 reductions, windows, elementwise, scalar, distances", (a) => {
    const rng = makeRng(9801);
    const iters = sanScale(80, 30);

    for (let i = 0; i < iters; i++) {
        const n = 1 + rng.int(40);
        const x = new Float32Array(n);
        const y = new Float32Array(n);
        for (let j = 0; j < n; j++) {
            x[j] = rng.float() * 10 - 5;
            y[j] = rng.float() * 10 - 5;
        }

        let rSum = 0;
        let rMax = -Infinity;
        let rMin = Infinity;
        let rArgmax = 0;
        let rArgmin = 0;
        let rL1 = 0;
        let rL2 = 0;
        let rDot = 0;
        let rDL2 = 0;
        let rDL1 = 0;
        let rDCheb = 0;
        for (let j = 0; j < n; j++) {
            rSum += x[j];
            if (x[j] > rMax) { rMax = x[j]; rArgmax = j; }
            if (x[j] < rMin) { rMin = x[j]; rArgmin = j; }
            rL1 += Math.abs(x[j]);
            rL2 += x[j] * x[j];
            rDot += x[j] * y[j];
            const d = Math.abs(x[j] - y[j]);
            rDL1 += d;
            rDL2 += d * d;
            if (d > rDCheb) rDCheb = d;
        }
        a.near(S.sum(x), rSum, 1e-3);
        a.eq(S.max(x), rMax);
        a.eq(S.min(x), rMin);
        a.eq(S.argmax(x), rArgmax);
        a.eq(S.argmin(x), rArgmin);
        a.near(S.normL1(x), rL1, 1e-3);
        a.near(S.normL2(x), Math.sqrt(rL2), 1e-3);
        a.near(S.mean(x), rSum / n, 1e-3);
        a.near(S.dot(x, y), rDot, 1e-2);
        a.near(S.distL2(x, y), Math.sqrt(rDL2), 1e-3);
        a.near(S.distL1(x, y), rDL1, 1e-3);
        a.near(S.distCheb(x, y), rDCheb, 1e-5);
        a.ok(S.distCos(x, x) < 1e-4);

        const out = new Float32Array(n);
        S.add(out, x, y);
        a.near(out[0], x[0] + y[0], 1e-5);
        S.sub(out, x, y);
        a.near(out[0], x[0] - y[0], 1e-5);
        S.mul(out, x, y);
        a.near(out[0], x[0] * y[0], 1e-4);
        const safeY = y.map((v) => (Math.abs(v) < 0.1 ? 1 : v));
        S.div(out, x, safeY);
        a.near(out[0], x[0] / safeY[0], 1e-4);
        S.abs(out, x);
        a.near(out[0], Math.abs(x[0]), 1e-6);

        const z = new Float32Array(x);
        S.fma(z, x, y);
        a.near(z[0], x[0] + x[0] * y[0], 1e-4);

        const sc = new Float32Array(x);
        S.scale(sc, 2.5);
        a.near(sc[0], x[0] * 2.5, 1e-4);
        S.addScalar(sc, -1);
        a.near(sc[0], x[0] * 2.5 - 1, 1e-4);

        const ay = new Float32Array(y);
        S.axpy(ay, 3, x);
        a.near(ay[0], y[0] + 3 * x[0], 1e-4);
        const af = new Float32Array(x);
        S.affine(af, 2, -3);
        a.near(af[0], 2 * x[0] - 3, 1e-4);

        const cl = new Float32Array(x);
        S.clamp(cl, -1, 1);
        for (let j = 0; j < n; j++) a.ok(cl[j] >= -1 && cl[j] <= 1);
        const th = new Float32Array(x);
        S.threshold(th, 0);
        for (let j = 0; j < n; j++) a.eq(th[j], x[j] > 0 ? 1 : 0);

        const k = Math.min(n, 3);
        const top = S.topkIndices(x, k);
        a.eq(top.length, k);
        a.eq(top[0], rArgmax);

        if (n >= 4) {
            const wMean = S.mean(x, 1, 2);
            a.near(wMean, (x[1] + x[2]) / 2, 1e-4);
            a.near(S.mean(x, { offset: 1, limit: 2 }), wMean, 1e-5);
            a.near(S.mean(x, {}), S.mean(x), 1e-5);
        }
        tr.hitN("random", 6, "f32.core");
    }

    const vArr = new Float32Array([2, 4, 4, 4, 5, 5, 7, 9]);
    a.near(S.variance(vArr), 4, 1e-5);
    const zn = new Float32Array(vArr);
    S.normalize(zn);
    a.near(S.mean(zn), 0, 1e-5);
    a.near(S.variance(zn), 1, 1e-4);
    tr.hitN("edge", 10, "variance/normalize");
});

t.test("activations, vector math, and BLAS gemv/gemvT/gemm", (a) => {
    const rng = makeRng(9802);
    const base = new Float32Array([-3, -1, -0.5, 0, 0.5, 1, 3, 7]);

    const c1 = new Float32Array(base);
    S.sigmoid(c1);
    a.eq(c1[3], 0.5);
    for (let i = 0; i < c1.length; i++) {
        a.ok(Math.abs(c1[i] - 1 / (1 + Math.exp(-base[i]))) < 0.02);
        if (i > 0) a.ok(c1[i] >= c1[i - 1]);
    }

    const c2 = new Float32Array(base);
    S.relu(c2);
    a.deep(Array.from(c2), [0, 0, 0, 0, 0.5, 1, 3, 7]);

    const c3 = new Float32Array(base);
    S.relu6(c3);
    a.deep(Array.from(c3), [0, 0, 0, 0, 0.5, 1, 3, 6]);

    const c4 = new Float32Array(base);
    S.leakyRelu(c4, 0.1);
    a.near(c4[0], -0.3, 1e-5);

    const c5 = new Float32Array(base);
    S.elu(c5, 1.0);
    a.near(c5[1], Math.exp(-1) - 1, 1e-5);

    const c6 = new Float32Array(base);
    S.tanhFast(c6);
    a.eq(c6[3], 0);
    for (let i = 0; i < c6.length; i++) a.ok(Math.abs(c6[i] - Math.tanh(base[i])) < 0.03);

    const c7 = new Float32Array(base);
    S.gelu(c7);
    a.near(c7[3], 0, 1e-6);

    const c8 = new Float32Array(base);
    S.silu(c8);
    a.near(c8[5], base[5] * c1[5], 1e-5);

    const c9 = new Float32Array(base);
    S.softmax(c9);
    a.near(S.sum(c9), 1, 1e-5);

    const c10 = new Float32Array(base);
    S.logSoftmax(c10);
    a.near(Math.exp(c10[7]), c9[7], 1e-4);

    const ve = new Float32Array([-1, 0, 1, 2]);
    S.vexp(ve);
    for (let i = 0; i < 4; i++) a.near(ve[i], Math.exp(i - 1), 1e-5);

    const pos = new Float32Array([1, 4, 9, 16]);
    const vl = new Float32Array(pos);
    S.vlog(vl);
    a.near(vl[1], Math.log(4), 1e-5);
    const vs = new Float32Array(pos);
    S.vsqrt(vs);
    a.deep(Array.from(vs), [1, 2, 3, 4]);
    const vr = new Float32Array(pos);
    S.vrsqrt(vr);
    a.near(vr[1], 0.5, 1e-4);
    const vi = new Float32Array(pos);
    S.vinv(vi);
    a.near(vi[1], 0.25, 1e-5);

    for (let it = 0; it < sanScale(30, 12); it++) {
        const m = 2 + rng.int(5);
        const n = 2 + rng.int(5);
        const k = 2 + rng.int(5);
        const A = new Float32Array(m * k);
        const B = new Float32Array(k * n);
        const x = new Float32Array(k);
        for (let j = 0; j < A.length; j++) A[j] = rng.float() * 2 - 1;
        for (let j = 0; j < B.length; j++) B[j] = rng.float() * 2 - 1;
        for (let j = 0; j < x.length; j++) x[j] = rng.float() * 2 - 1;

        const y6 = new Float32Array(m).fill(1);
        S.gemv(y6, A, x, m, k, 2);
        const y7 = new Float32Array(m).fill(1);
        S.gemv(y7, A, x, m, k, 1, 2);
        for (let r = 0; r < m; r++) {
            let s = 2;
            for (let c = 0; c < k; c++) s += A[r * k + c] * x[c];
            a.near(y6[r], s, 1e-4);
            a.near(y7[r], s, 1e-4);
        }

        const yt = new Float32Array(k);
        const xm = new Float32Array(m).fill(1);
        S.gemvT(yt, A, xm, m, k, 0);
        for (let c = 0; c < k; c++) {
            let s = 0;
            for (let r = 0; r < m; r++) s += A[r * k + c];
            a.near(yt[c], s, 1e-4);
        }

        const C = new Float32Array(m * n).fill(1);
        S.gemm(C, A, B, m, n, k, 1.5, 0.5);
        for (let r = 0; r < m; r++) {
            for (let c = 0; c < n; c++) {
                let s = 0;
                for (let p = 0; p < k; p++) s += A[r * k + p] * B[p * n + c];
                a.near(C[r * n + c], 1.5 * s + 0.5, 1e-3);
            }
        }
        tr.hitN("random", 3, "blas");
    }

    a.throws(() => S.min(new Float32Array(0)), RangeError);
    a.throws(() => S.argmax(new Float32Array(0)), RangeError);
    a.throws(() => S.mean(base, { offset: 1 }), TypeError);
    a.throws(() => S.mean(base, { length: 2, limit: 2 }), TypeError);
    a.throws(() => S.mean(base, { bogus: 1 }), TypeError);
    tr.hitN("edge", 30, "activations/errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

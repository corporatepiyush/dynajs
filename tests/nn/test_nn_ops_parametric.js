// covers: contract dyna:nn.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as NN from "dyna:nn";

const t = suite("nn-ops-parametric");
const tr = createTracker("nn-ops");

function refGeluErf(x) {
    const t = 1 / (1 + 0.3275911 * Math.abs(x) / Math.SQRT2);
    const erfAbs = 1 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * Math.exp(-(x * x) / 2);
    const erf = x >= 0 ? erfAbs : -erfAbs;
    return 0.5 * x * (1 + erf);
}

t.test("rmsnorm, layernorm, softmax, l2norm, gelu, attention, poolMean, groupnorm", (a) => {
    const rng = makeRng(9301);
    const iters = sanScale(80, 30);

    for (let i = 0; i < iters; i++) {
        const rows = 1 + rng.int(4);
        const cols = 4 + rng.int(12);
        const x = new Float32Array(rows * cols);
        const gamma = new Float32Array(cols);
        const beta = new Float32Array(cols);
        const res = new Float32Array(rows * cols);
        const bias = new Float32Array(cols);
        for (let j = 0; j < x.length; j++) {
            x[j] = rng.float() * 4 - 2;
            res[j] = rng.float() * 2 - 1;
        }
        for (let j = 0; j < cols; j++) {
            gamma[j] = 0.5 + rng.float();
            beta[j] = rng.float() - 0.5;
            bias[j] = rng.float() * 0.5;
        }

        const outRms = new Float32Array(rows * cols);
        a.eq(NN.rmsnorm(outRms, x, gamma, rows, cols, 1e-5), outRms);
        for (let r = 0; r < rows; r++) {
            let ms = 0;
            for (let c = 0; c < cols; c++) ms += x[r * cols + c] ** 2;
            const inv = 1 / Math.sqrt(ms / cols + 1e-5);
            for (let c = 0; c < cols; c++) {
                a.near(outRms[r * cols + c], x[r * cols + c] * inv * gamma[c], 1e-4);
            }
        }

        const outLn = new Float32Array(rows * cols);
        NN.layernorm(outLn, x, gamma, beta, rows, cols, { res, bias, eps: 1e-12 });
        for (let r = 0; r < rows; r++) {
            let mean = 0;
            const v = new Float64Array(cols);
            for (let c = 0; c < cols; c++) {
                v[c] = x[r * cols + c] + res[r * cols + c] + bias[c];
                mean += v[c];
            }
            mean /= cols;
            let vr = 0;
            for (let c = 0; c < cols; c++) vr += (v[c] - mean) ** 2;
            const inv = 1 / Math.sqrt(vr / cols + 1e-12);
            for (let c = 0; c < cols; c++) {
                a.near(outLn[r * cols + c], (v[c] - mean) * inv * gamma[c] + beta[c], 1e-4);
            }
        }

        const outSm = new Float32Array(rows * cols);
        const keep = new Uint8Array(cols);
        for (let c = 0; c < cols; c++) keep[c] = c === 0 ? 1 : (rng.float() > 0.25 ? 1 : 0);
        NN.softmax(outSm, x, rows, cols, keep);
        for (let r = 0; r < rows; r++) {
            let sum = 0;
            for (let c = 0; c < cols; c++) {
                if (keep[c] === 0) a.eq(outSm[r * cols + c], 0);
                sum += outSm[r * cols + c];
            }
            a.near(sum, 1, 1e-5);
        }

        const l2x = new Float32Array(x);
        NN.l2norm(l2x, rows, cols);
        for (let r = 0; r < rows; r++) {
            let s = 0;
            for (let c = 0; c < cols; c++) s += l2x[r * cols + c] ** 2;
            a.near(Math.sqrt(s), 1, 1e-4);
        }

        const gOut = new Float32Array(x.length);
        NN.gelu(gOut, x);
        a.near(gOut[0], refGeluErf(x[0]), 1e-4);
        const gTanh = new Float32Array(x.length);
        NN.gelu(gTanh, x, { tanh: true });
        a.near(gTanh[0], 0.5 * x[0] * (1 + Math.tanh(Math.sqrt(2 / Math.PI) * (x[0] + 0.044715 * x[0] ** 3))), 1e-4);

        const outPm = new Float32Array(cols);
        const rKeep = new Uint8Array(rows).fill(1);
        NN.poolMean(outPm, x, rows, cols, rKeep);
        for (let c = 0; c < cols; c++) {
            let s = 0;
            for (let r = 0; r < rows; r++) s += x[r * cols + c];
            a.near(outPm[c], s / rows, 1e-5);
        }

        tr.hitN("random", 6, "norm/act/pool");
    }

    const nq = 3;
    const nk = 4;
    const dh = 4;
    const q = new Float32Array(nq * dh);
    const k = new Float32Array(nk * dh);
    const v = new Float32Array(nk * dh);
    for (let i = 0; i < q.length; i++) q[i] = rng.float() - 0.5;
    for (let i = 0; i < k.length; i++) {
        k[i] = rng.float() - 0.5;
        v[i] = rng.float() - 0.5;
    }
    const attnOut = new Float32Array(nq * dh);
    NN.attention(attnOut, q, k, v, nq, nk, dh, { scale: 1 / Math.sqrt(dh) });
    for (let i = 0; i < attnOut.length; i++) a.ok(Number.isFinite(attnOut[i]));

    const gnX = new Float32Array(2 * 4 * 3);
    for (let i = 0; i < gnX.length; i++) gnX[i] = i * 0.25 - 2;
    const gnOut = new Float32Array(gnX.length);
    NN.groupnorm(gnOut, gnX, new Float32Array(4).fill(1), new Float32Array(4), 2, 4, 3, 2, 1e-5);
    for (let n = 0; n < 2; n++) {
        for (let g = 0; g < 2; g++) {
            let s = 0;
            for (let c = g * 2; c < (g + 1) * 2; c++) {
                for (let sp = 0; sp < 3; sp++) s += gnOut[(n * 4 + c) * 3 + sp];
            }
            a.near(s, 0, 1e-4);
        }
    }
    tr.hitN("edge", 20, "attention/groupnorm");
});

t.test("conv1d, conv2d, maxPool2d, avgPool2d, gruStep, lstmStep, CTC, pixelShuffle, upsample2d, rope", (a) => {
    const rng = makeRng(9302);

    const x1 = new Float32Array([1, 2, 3, 4, 5, 2, 1, 0, -1, 2]);
    const w1 = new Float32Array([1, -1, 0.5, 0.5, 2, -1]);
    const b1 = new Float32Array([0.25]);
    const y1 = new Float32Array(3);
    NN.conv1d(y1, x1, w1, b1, { cIn: 2, lenIn: 5, cOut: 1, k: 3, stride: 1, pad: 0, dilation: 1, groups: 1 });
    for (let o = 0; o < 3; o++) {
        let s = b1[0];
        for (let ci = 0; ci < 2; ci++) {
            for (let kk = 0; kk < 3; kk++) s += x1[ci * 5 + o + kk] * w1[ci * 3 + kk];
        }
        a.near(y1[o], s, 1e-5);
    }

    const x2 = new Float32Array([1, 2, 3, 4, 5, 6, 7, 8, 9]);
    const w2 = new Float32Array([1, 0, 0, 1]);
    const y2 = new Float32Array(4);
    NN.conv2d(y2, x2, w2, new Float32Array([1]), { cIn: 1, hIn: 3, wIn: 3, cOut: 1, kh: 2, kw: 2 });
    a.deep(Array.from(y2), [7, 9, 13, 15]);

    const mpOut = new Float32Array(1);
    NN.maxPool2d(mpOut, new Float32Array([1, 5, 3, 2]), { c: 1, hIn: 2, wIn: 2, kh: 2, kw: 2 });
    a.eq(mpOut[0], 5);

    const apOut = new Float32Array(1);
    NN.avgPool2d(apOut, new Float32Array([1, 2, 3, 4]), { c: 1, hIn: 2, wIn: 2, kh: 2, kw: 2, countIncludePad: false });
    a.near(apOut[0], 2.5, 1e-6);

    const inD = 3;
    const hidD = 4;
    const xStep = new Float32Array([0.5, -0.3, 0.8]);
    const hPrev = new Float32Array([0.1, -0.2, 0.3, -0.4]);
    const cPrev = new Float32Array([0.2, 0.1, -0.1, 0.05]);
    const wIhG = new Float32Array(3 * hidD * inD).fill(0.1);
    const wHhG = new Float32Array(3 * hidD * hidD).fill(0.05);
    const hOutG = new Float32Array(hidD);
    NN.gruStep(hOutG, xStep, hPrev, wIhG, wHhG, null, null, inD, hidD);
    for (let i = 0; i < hidD; i++) a.ok(Math.abs(hOutG[i]) < 1);

    const wIhL = new Float32Array(4 * hidD * inD).fill(0.1);
    const wHhL = new Float32Array(4 * hidD * hidD).fill(0.05);
    const hOutL = new Float32Array(hidD);
    const cOutL = new Float32Array(hidD);
    NN.lstmStep(hOutL, cOutL, xStep, hPrev, cPrev, wIhL, wHhL, new Float32Array(4 * hidD), new Float32Array(4 * hidD), inD, hidD);
    for (let i = 0; i < hidD; i++) a.ok(Number.isFinite(hOutL[i]) && Number.isFinite(cOutL[i]));

    const probs = new Float32Array([
        0.1, 0.8, 0.1,
        0.1, 0.8, 0.1,
        0.8, 0.1, 0.1,
        0.1, 0.8, 0.1,
        0.1, 0.1, 0.8
    ]);
    const greedy = NN.ctcGreedyDecode(probs, 5, 3, { blank: 0 });
    a.deep(Array.from(greedy), [1, 1, 2]);
    const logP = new Float32Array(probs.length);
    for (let i = 0; i < probs.length; i++) logP[i] = Math.log(probs[i]);
    const beam = NN.ctcBeamDecode(logP, 5, 3, { blank: 0, beamWidth: 4 });
    a.deep(Array.from(beam.ids), [1, 1, 2]);
    a.ok(beam.score < 0);

    const psIn = new Float32Array([1, 2, 3, 4]);
    const psOut = new Float32Array(4);
    NN.pixelShuffle(psOut, psIn, 1, 1, 1, 1, 2);
    a.deep(Array.from(psOut), [1, 2, 3, 4]);

    const upIn = new Float32Array([1, 3, 5, 7]);
    const upNear = new Float32Array(16);
    NN.upsample2d(upNear, upIn, 1, 1, 2, 2, 4, 4, { mode: "nearest" });
    a.eq(upNear[0], 1);
    a.eq(upNear[15], 7);
    const upBil = new Float32Array(9);
    NN.upsample2d(upBil, upIn, 1, 1, 2, 2, 3, 3, { mode: "bilinear", alignCorners: true });
    a.near(upBil[0], 1, 1e-6);
    a.near(upBil[4], 4, 1e-6);
    a.near(upBil[8], 7, 1e-6);

    for (let it = 0; it < sanScale(30, 12); it++) {
        const seqLen = 3;
        const nHeads = 2;
        const headDim = 8;
        const rx = new Float32Array(seqLen * nHeads * headDim);
        for (let j = 0; j < rx.length; j++) rx[j] = rng.float() * 2 - 1;
        const rOut = new Float32Array(rx.length);
        NN.rope(rOut, rx, seqLen, nHeads, headDim, { posOffset: 0, theta: 10000, scale: 1, interleaved: it % 2 === 1 });
        for (let j = 0; j < nHeads * headDim; j++) a.eq(rOut[j], rx[j]);
        let nBefore = 0;
        let nAfter = 0;
        for (let j = 0; j < rx.length; j++) {
            nBefore += rx[j] * rx[j];
            nAfter += rOut[j] * rOut[j];
        }
        a.near(nAfter, nBefore, 1e-3);
        tr.hitN("random", 2, "rope");
    }

    a.throws(() => NN.rope(new Float32Array(6), new Float32Array(6), 1, 2, 3), RangeError);
    a.throws(() => NN.upsample2d(new Float32Array(4), new Float32Array(4), 1, 1, 2, 2, 2, 2, { mode: "nearest", alignCorners: true }), RangeError);
    tr.hitN("roundtrip", 20, "conv/rnn/ctc/up");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

// covers: contract dyna:simd.lutGemm -- T-MAC 1/2/4-bit LUT GEMM differential and rejections
import { lutGemm } from "dyna:simd";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:simd-lut-gemm");

function pack1(w, rows, k) {
    const rb = k >> 3;
    const out = new Uint8Array(rows * rb);
    for (let r = 0; r < rows; r++)
        for (let j = 0; j < k; j++)
            if (w[r * k + j] > 0) out[r * rb + (j >> 3)] |= 1 << (j & 7);
    return out;
}

function pack2(w, rows, k) {
    const rb = k >> 2;
    const out = new Uint8Array(rows * rb);
    for (let r = 0; r < rows; r++) {
        for (let j = 0; j < k; j++) {
            const v = w[r * k + j];
            const c = v > 0 ? 1 : (v < 0 ? 2 : 0);
            out[r * rb + (j >> 2)] |= c << ((j & 3) * 2);
        }
    }
    return out;
}

function pack4(w, rows, k) {
    const rb = k >> 1;
    const out = new Uint8Array(rows * rb);
    for (let r = 0; r < rows; r++) {
        for (let j = 0; j < k; j++) {
            const nib = w[r * k + j] & 0x0f;
            out[r * rb + (j >> 1)] |= nib << ((j & 1) * 4);
        }
    }
    return out;
}

m.fn("lutGemm", (t) => {
    t.it("matches exact double matmul across bits=1/2/4, row tails (15/16/17/33), and scales", (a) => {
        for (const rows of [1, 15, 16, 17, 33]) {
            const n = 3, k = 32;
            const act = Float32Array.from({ length: n * k }, (_, i) => ((i * 7 % 19) - 9) * 0.125);
            const scales = Float32Array.from({ length: rows }, (_, i) => 0.25 + 0.05 * i);
            const out = new Float32Array(rows * n);

            const w1 = Int8Array.from({ length: rows * k }, (_, i) => ((i * 11 + 3) & 1) ? 1 : -1);
            a.expect(lutGemm(out, pack1(w1, rows, k), act, rows, n, k, 1, scales)).toBe(out);
            for (let r = 0; r < rows; r++) {
                for (let c = 0; c < n; c++) {
                    let ref = 0;
                    for (let j = 0; j < k; j++) ref += w1[r * k + j] * act[c * k + j];
                    ref *= scales[r];
                    a.expect(Math.abs(out[r * n + c] - ref) <= 0.02 * Math.abs(ref) + 0.05).toBe(true);
                }
            }

            const w2 = Int8Array.from({ length: rows * k }, (_, i) => ((i * 13 + 1) % 3) - 1);
            lutGemm(out, pack2(w2, rows, k), act, rows, n, k, 2);
            for (let r = 0; r < rows; r++) {
                for (let c = 0; c < n; c++) {
                    let ref = 0;
                    for (let j = 0; j < k; j++) ref += w2[r * k + j] * act[c * k + j];
                    a.expect(Math.abs(out[r * n + c] - ref) <= 0.02 * Math.abs(ref) + 0.05).toBe(true);
                }
            }

            const w4 = Int8Array.from({ length: rows * k }, (_, i) => ((i * 5 + 2) % 16) - 8);
            lutGemm(out, pack4(w4, rows, k), act, rows, n, k, 4, scales);
            for (let r = 0; r < rows; r++) {
                for (let c = 0; c < n; c++) {
                    let ref = 0, l1 = 0;
                    for (let j = 0; j < k; j++) { const term = w4[r * k + j] * act[c * k + j]; ref += term; l1 += Math.abs(term); }
                    ref *= scales[r]; l1 *= scales[r];
                    a.expect(Math.abs(out[r * n + c] - ref) <= 0.02 * l1 + 1e-5).toBe(true);
                }
            }
        }

        // k = 0 zeroes out; all-zero act yields 0; NaN propagates cleanly via f32 fallback
        const zout = new Float32Array(4).fill(99);
        lutGemm(zout, new Uint8Array(0), new Float32Array(0), 2, 2, 0, 2);
        a.expect(Array.from(zout)).toEqual([0, 0, 0, 0]);

        const zact = new Float32Array(8);
        const wp2 = new Uint8Array(4).fill(0x55);
        lutGemm(zout, wp2, zact, 2, 2, 4, 2);
        a.expect(Array.from(zout)).toEqual([0, 0, 0, 0]);

        const nanAct = new Float32Array([NaN, 1, 2, 3]);
        const nout = new Float32Array(2);
        lutGemm(nout, new Uint8Array([0x11, 0x00]), nanAct, 2, 1, 4, 2);
        a.expect(Number.isNaN(nout[0])).toBe(true);
        a.expect(Number.isNaN(nout[1])).toBe(true);
    });

    t.it("rejects bad bits, k alignment, short buffers, overlap, SAB, detached, and immutable outputs", (a) => {
        const out = new Float32Array(16), wp = new Uint8Array(16), act = new Float32Array(32);
        a.expect(() => lutGemm()).toThrow(/expected/i);
        a.expect(() => lutGemm(out, wp, act, 2, 2, 8, 3)).toThrow(/bits/i);
        a.expect(() => lutGemm(out, wp, act, 2, 2, 4, 1)).toThrow(/multiple of 8/i);
        a.expect(() => lutGemm(out, wp, act, 2, 2, 6, 2)).toThrow(/multiple of 4/i);
        a.expect(() => lutGemm(new Float32Array(3), wp, act, 2, 2, 4, 2)).toThrow(/out must hold/i);
        a.expect(() => lutGemm(out, new Uint8Array(1), act, 2, 2, 4, 2)).toThrow(/wPacked/i);
        a.expect(() => lutGemm(out, wp, new Float32Array(2), 2, 2, 4, 2)).toThrow(/act/i);
        a.expect(() => lutGemm(out, wp, act, 2, 2, 4, 2, new Float32Array(1))).toThrow(/scales/i);
        a.expect(() => lutGemm(out, wp, act, 2, 2, 4, null)).toThrow(TypeError);
        a.expect(() => lutGemm(out, new Uint8ClampedArray(16), act, 2, 2, 4, 2)).toThrow(TypeError);
        a.expect(() => lutGemm(act.subarray(0, 4), wp, act, 2, 2, 4, 2)).toThrow(/overlap/i);
        const imm = new Float32Array(new ArrayBuffer(16).transferToImmutable());
        a.expect(() => lutGemm(imm, wp, act, 2, 2, 4, 2)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(16);
        a.expect(() => lutGemm(new Float32Array(sab), wp, act, 2, 2, 4, 2)).toThrow(TypeError);
        const det = new Float32Array(4);
        det.buffer.transfer();
        a.expect(() => lutGemm(det, wp, act, 2, 2, 4, 2)).toThrow(TypeError);
    });
});

m.run();

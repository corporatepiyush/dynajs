// covers: contract dyna:nn.rope -- Rotary Positional Embedding half-split, interleaved, scaling, and rejections
import { rope } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-rope");

m.fn("rope", (t) => {
    t.it("matches exact cos/sin formulas for half-split and interleaved, preserves norm, supports in-place and scale/posOffset", (a) => {
        const x = new Float32Array([1, 2, 3, 4, 5, 6, 7, 8]);
        const out = new Float32Array(8);
        a.expect(rope(out, x, 1, 2, 4)).toBe(out);
        a.expect(Array.from(out)).toEqual(Array.from(x)); // posOffset = 0 is identity

        rope(out, x, 1, 2, 4, { posOffset: 2, theta: 10000, scale: 2, interleaved: false });
        // pos / scale = 1.0
        a.expect(Math.abs(out[0] - (1 * Math.cos(1) - 3 * Math.sin(1))) < 1e-5).toBe(true);
        a.expect(Math.abs(out[2] - (1 * Math.sin(1) + 3 * Math.cos(1))) < 1e-5).toBe(true);
        const f1 = Math.pow(10000, -2 / 4);
        a.expect(Math.abs(out[1] - (2 * Math.cos(f1) - 4 * Math.sin(f1))) < 1e-5).toBe(true);
        a.expect(Math.abs(out[3] - (2 * Math.sin(f1) + 4 * Math.cos(f1))) < 1e-5).toBe(true);

        rope(out, x, 1, 2, 4, { posOffset: 1, interleaved: true });
        a.expect(Math.abs(out[0] - (1 * Math.cos(1) - 2 * Math.sin(1))) < 1e-5).toBe(true);
        a.expect(Math.abs(out[1] - (1 * Math.sin(1) + 2 * Math.cos(1))) < 1e-5).toBe(true);

        // In-place & heap scratch (headDim = 300 > 2 * 128)
        const inp = new Float32Array(x);
        rope(inp, inp, 1, 2, 4, { posOffset: 1, interleaved: true });
        a.expect(inp).toBeAllClose(out, 1e-6, 1e-6);

        const big = new Float32Array(300).fill(1);
        rope(big, big, 1, 1, 300, { posOffset: 5 });
        const normSq = big.reduce((s, v) => s + v * v, 0);
        a.expect(Math.abs(normSq - 300) < 1e-2).toBe(true);

        // pos = 0 preserves -0, +/-Inf, NaN verbatim (both seqLen=1 and seqLen=2)
        const sp = new Float32Array([-0, Infinity, -Infinity, NaN]);
        const spo = new Float32Array(4);
        rope(spo, sp, 1, 1, 4, { posOffset: 0 });
        a.expect(Object.is(spo[0], -0)).toBe(true);
        a.expect(spo[1]).toBe(Infinity);
        a.expect(spo[2]).toBe(-Infinity);
        a.expect(Number.isNaN(spo[3])).toBe(true);
        const sp2 = new Float32Array([-0, Infinity, -Infinity, NaN, 1, 2, 3, 4]);
        const spo2 = new Float32Array(8);
        rope(spo2, sp2, 2, 1, 4, { posOffset: 0 });
        a.expect(Object.is(spo2[0], -0)).toBe(true);
        a.expect(spo2[1]).toBe(Infinity);
        a.expect(spo2[2]).toBe(-Infinity);
        a.expect(Number.isNaN(spo2[3])).toBe(true);

        // Multi-token (seqLen = 2, head 1) check
        const x2 = Float32Array.from({ length: 16 }, (_, i) => i + 1);
        const o2 = new Float32Array(16);
        rope(o2, x2, 2, 2, 4, { posOffset: 1 });
        a.expect(Math.abs(o2[12] - (13 * Math.cos(2) - 15 * Math.sin(2))) < 1e-5).toBe(true);

        // Overflowing pos / scale yields NaN cleanly
        const no = new Float32Array(8);
        rope(no, x, 1, 2, 4, { posOffset: 1, scale: 1e-320 });
        a.expect(Number.isNaN(no[0])).toBe(true);

        // Empty seqLen is a no-op
        const emp = new Float32Array(0);
        a.expect(rope(emp, emp, 0, 2, 4)).toBe(emp);
    });

    t.it("rejects odd headDim, bad theta/scale/posOffset, hostile getter transfer, partial overlap, strict opts, SAB, immutable, detached", (a) => {
        const x = new Float32Array(8), o = new Float32Array(8);
        a.expect(() => rope()).toThrow(/expected/i);
        a.expect(() => rope(o, x, 1, 2, 3)).toThrow(/even/i);
        a.expect(() => rope(o, x, 1, 2, 4, { theta: 0.5 })).toThrow(/theta/i);
        a.expect(() => rope(o, x, 1, 2, 4, { theta: NaN })).toThrow(/theta/i);
        a.expect(() => rope(o, x, 1, 2, 4, { scale: 0 })).toThrow(/scale/i);
        a.expect(() => rope(o, x, 1, 2, 4, { posOffset: -1 })).toThrow(RangeError);
        a.expect(() => rope(o, x, 1, 2, 4, { posOffset: null })).toThrow(TypeError);
        a.expect(() => rope(o, x, 1, 2, 4, { theta: null })).toThrow(TypeError);
        a.expect(() => rope(o, x, 1, 2, 4, { scale: null })).toThrow(TypeError);
        a.expect(() => rope(o, x, 1, 2, 4, { interleaved: null })).toThrow(TypeError);
        a.expect(() => rope(new Float32Array(24), new Float32Array(24), 3, 2, 4, { posOffset: Number.MAX_SAFE_INTEGER })).toThrow(RangeError);
        a.expect(() => rope(o, x, 1, 2, 4, { bogus: 1 })).toThrow(/unknown option/i);
        a.expect(() => rope(x.subarray(1, 5), x.subarray(0, 4), 1, 1, 4)).toThrow(/overlap/i);
        const ho = new Float32Array(8), hx = new Float32Array(8);
        a.expect(() => rope(ho, hx, 1, 2, 4, {
            get theta() { ho.buffer.transfer(); hx.buffer.transfer(); return 10000; },
        })).toThrow(/detached/i);
        const imm = new Float32Array(new ArrayBuffer(32).transferToImmutable());
        a.expect(() => rope(imm, x, 1, 2, 4)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(32);
        a.expect(() => rope(new Float32Array(sab), x, 1, 2, 4)).toThrow(TypeError);
        const det = new Float32Array(8);
        det.buffer.transfer();
        a.expect(() => rope(det, x, 1, 2, 4)).toThrow(TypeError);
    });
});

m.run();

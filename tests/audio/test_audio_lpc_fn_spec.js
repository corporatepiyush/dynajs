// covers: contract dyna:audio.lpc -- AR(2) recovery, impulse, order boundaries, silence, stability, validation
import { lpc } from "dyna:audio";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:audio-lpc");

m.fn("lpc", (t) => {
    t.it("recovers AR(2) coefficients, handles order=1/128, impulse, and silence", (a) => {
        const n = 1024;
        const x = new Float32Array(n);
        let seed = 0x12345678, y1 = 0, y2 = 0;
        for (let i = 0; i < n; i++) {
            seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
            const e = (seed >>> 8) / 16777216 - 0.5;
            const y = 1.1 * y1 - 0.5 * y2 + e;
            x[i] = y; y2 = y1; y1 = y;
        }
        const r = lpc(x, 2);
        a.expect(r.coeffs.length).toBe(3);
        a.expect(r.reflection.length).toBe(2);
        a.expect(r.coeffs[0]).toBe(1);
        a.expect(Math.abs(r.coeffs[1] + 1.1) < 0.08).toBe(true);
        a.expect(Math.abs(r.coeffs[2] - 0.5) < 0.08).toBe(true);
        a.expect(r.error > 0).toBe(true);
        a.expect(Math.abs(r.reflection[0]) < 1 && Math.abs(r.reflection[1]) < 1).toBe(true);

        const r1 = lpc(new Float32Array([1, 2]), 1);
        a.expect(r1.coeffs.length).toBe(2);
        a.expect(r1.coeffs[0]).toBe(1);
        const r128 = lpc(x, 128);
        a.expect(r128.coeffs.length).toBe(129);
        a.expect(r128.reflection.length).toBe(128);

        const imp = lpc(new Float32Array([1, 0, 0, 0, 0, 0]), 3);
        a.expect(imp.coeffs[0]).toBe(1);
        a.expect(imp.coeffs[1] === 0 && imp.coeffs[2] === 0 && imp.coeffs[3] === 0).toBe(true);
        a.expect(imp.error).toBe(1);

        const s = lpc(new Float32Array([-0, 0, -0, 0, 0, 0]), 3);
        a.expect(Array.from(s.coeffs)).toEqual([1, 0, 0, 0]);
        a.expect(Array.from(s.reflection)).toEqual([0, 0, 0]);
        a.expect(s.error).toBe(0);
    });

    t.it("rejects out-of-range/non-int order, short/non-finite signals, wrong type, detached, and SAB", (a) => {
        a.expect(() => lpc()).toThrow(/expected/i);
        a.expect(() => lpc(new Float32Array(16), 0)).toThrow(RangeError);
        a.expect(() => lpc(new Float32Array(16), 1.5)).toThrow(RangeError);
        a.expect(() => lpc(new Float32Array(256), 129)).toThrow(RangeError);
        a.expect(() => lpc(new Float32Array(4), 4)).toThrow(RangeError);
        a.expect(() => lpc(new Float32Array([1, 2, NaN, 4, 5]), 2)).toThrow(/finite/i);
        a.expect(() => lpc(new Float32Array([1, 2, -Infinity, 4, 5]), 2)).toThrow(/finite/i);
        a.expect(() => lpc(new Float32Array(new SharedArrayBuffer(32)), 2)).toThrow(TypeError);
        a.expect(() => lpc(new Int16Array(16), 2)).toThrow(TypeError);
        const det = new Float32Array(16);
        det.buffer.transfer();
        a.expect(() => lpc(det, 2)).toThrow(TypeError);
    });
});

m.run();

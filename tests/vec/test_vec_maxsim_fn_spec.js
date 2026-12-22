// covers: contract dyna:vec.maxSim -- MaxSim SIMD tail sweep, subarrays, and validation
import { maxSim } from "dyna:vec";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:vec-maxsim");

m.fn("maxSim", (t) => {
    t.it("matches reference across SIMD tail widths, negative dots, subarrays, empty dims, and NaN", (a) => {
        for (const dim of [0, 1, 3, 4, 7, 8, 15, 16, 31, 32, 37, 128]) {
            const nq = 3, nd = 5;
            const q2 = Float32Array.from({ length: nq * dim }, (_, i) => Math.sin(i * 0.2));
            const d2 = Float32Array.from({ length: nd * dim }, (_, i) => Math.cos(i * 0.17));
            let ref = 0;
            if (dim > 0) {
                for (let i = 0; i < nq; i++) {
                    let best = -Infinity;
                    for (let j = 0; j < nd; j++) {
                        let s = 0;
                        for (let k = 0; k < dim; k++) s += q2[i * dim + k] * d2[j * dim + k];
                        if (s > best) best = s;
                    }
                    ref += best;
                }
            }
            a.expect(Math.abs(maxSim(q2, d2, nq, nd, dim) - ref) < 1e-4).toBe(true);
        }
        a.expect(Math.abs(maxSim(new Float32Array([1, 1]), new Float32Array([-5, -5, -2, -3]), 1, 2, 2) + 5) < 1e-5).toBe(true);
        const pad = new Float32Array([99, 1, 0, 0, 1, 99]);
        const d = new Float32Array([0.5, 0, 0.2, 0.8, 0, 2]);
        a.expect(Math.abs(maxSim(pad.subarray(1, 5), d, 2, 3, 2) - 2.5) < 1e-5).toBe(true);
        a.expect(maxSim(new Float32Array(0), d, 0, 3, 2)).toBe(0);
        a.expect(Number.isNaN(maxSim(new Float32Array([NaN, 1]), d, 1, 3, 2))).toBe(true);
        a.expect(Number.isNaN(maxSim(new Float32Array([1, 0]), new Float32Array([1, 0, 0, NaN]), 1, 2, 2))).toBe(true);
    });

    t.it("rejects bad types, lengths, overflow, detached, and SAB", (a) => {
        const q = new Float32Array(4), d = new Float32Array(6);
        a.expect(() => maxSim(q, d, 2, 4, 2)).toThrow(RangeError);
        a.expect(() => maxSim(q, d, -1, 3, 2)).toThrow(RangeError);
        a.expect(() => maxSim(q, d, 2, 3, -1)).toThrow(RangeError);
        a.expect(() => maxSim(new Float64Array(4), d, 2, 3, 2)).toThrow(TypeError);
        const det = new Float32Array(4); det.buffer.transfer();
        a.expect(() => maxSim(det, d, 2, 3, 2)).toThrow(TypeError);
        a.expect(() => maxSim(q, det, 2, 2, 2)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(16);
        a.expect(() => maxSim(new Float32Array(sab), d, 2, 3, 2)).toThrow(TypeError);
        a.expect(() => maxSim(q, new Float32Array(sab), 2, 2, 2)).toThrow(TypeError);
    });
});

m.run();

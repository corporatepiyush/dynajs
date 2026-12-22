// covers: contract dyna:vec.muveraEncode -- exact kSim=0, reps scaling, determinism, ranking, CountSketch, fillEmpty, edges, rejections
import { muveraEncode } from "dyna:vec";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:vec-muvera");

function dot(a, b) {
    let s = 0;
    for (let i = 0; i < a.length; i++) s += a[i] * b[i];
    return s;
}

m.fn("muveraEncode", (t) => {
    t.it("produces exact dot for kSim=0/reps=4, is deterministic, ranks matching docs higher, and supports CountSketch/fillEmpty/empty", (a) => {
        const q0 = new Float32Array([1, 2, 3, -1, 0, 2]);
        const d0 = new Float32Array([2, 0, 1, 0, 4, -1, 1, 2, 3]);
        const fq0 = muveraEncode(q0, 2, 3, { reps: 1, kSim: 0, isQuery: true, seed: 42 });
        const fd0 = muveraEncode(d0, 3, 3, { reps: 1, kSim: 0, isQuery: false, seed: 42 });
        a.expect(Math.abs(dot(fq0, fd0) - 9) < 1e-5).toBe(true);

        // 1/sqrt(reps) scaling preserves expected dot across multiple reps
        const fq4 = muveraEncode(q0, 2, 3, { reps: 4, kSim: 0, isQuery: true, seed: 42 });
        const fd4 = muveraEncode(d0, 3, 3, { reps: 4, kSim: 0, isQuery: false, seed: 42 });
        a.expect(Math.abs(dot(fq4, fd4) - 9) < 1e-4).toBe(true);
        // isQuery ignores fillEmpty
        const fq4f = muveraEncode(q0, 2, 3, { reps: 4, kSim: 0, isQuery: true, fillEmpty: true, seed: 42 });
        a.expect(Array.from(fq4f)).toEqual(Array.from(fq4));

        const dim = 16;
        const q = Float32Array.from({ length: 32 }, (_, i) => ((i % 7) + 1) * 0.2);
        const good = Float32Array.from(q, (v) => v * 0.95 + 0.05);
        const bad = Float32Array.from(q, (v, i) => (i & 1 ? -v : -v * 0.5));
        const oq = { reps: 8, kSim: 3, isQuery: true, seed: 12345 };
        const od = { reps: 8, kSim: 3, isQuery: false, fillEmpty: true, seed: 12345 };
        const fq = muveraEncode(q, 2, dim, oq);
        const fg1 = muveraEncode(good, 2, dim, od);
        const fg2 = muveraEncode(good, 2, dim, od);
        const fb = muveraEncode(bad, 2, dim, od);
        a.expect(fq.length).toBe(8 * 8 * 16);
        a.expect(Array.from(fg1)).toEqual(Array.from(fg2));
        a.expect(dot(fq, fg1) > dot(fq, fb)).toBe(true);

        // fillEmpty populates all buckets with the single vector's mean
        const filled = muveraEncode(new Float32Array([1, 2, 3, 4]), 1, 4, { reps: 1, kSim: 2, fillEmpty: true, seed: 9 });
        const sparse = muveraEncode(new Float32Array([1, 2, 3, 4]), 1, 4, { reps: 1, kSim: 2, fillEmpty: false, seed: 9 });
        a.expect(filled.filter((v) => v !== 0).length).toBe(16);
        a.expect(sparse.filter((v) => v !== 0).length).toBe(4);

        // CountSketch projDim < dim, projDim == dim identity, max safe seed, outDim == 65536, subarray offset
        const cs = muveraEncode(q, 2, dim, { reps: 2, kSim: 2, projDim: 8, seed: 3 });
        a.expect(cs.length).toBe(2 * 4 * 8);
        const id1 = muveraEncode(q, 2, dim, { reps: 2, kSim: 2, projDim: 0, seed: 3 });
        const id2 = muveraEncode(q, 2, dim, { reps: 2, kSim: 2, projDim: dim, seed: 3 });
        a.expect(Array.from(id1)).toEqual(Array.from(id2));
        const maxS = muveraEncode(q0.subarray(3, 6), 1, 3, { reps: 1, kSim: 0, seed: Number.MAX_SAFE_INTEGER });
        a.expect(maxS.length).toBe(3);
        const cap = muveraEncode(new Float32Array(64), 1, 64, { reps: 64, kSim: 4 });
        a.expect(cap.length).toBe(65536);

        const emp = muveraEncode(new Float32Array(0), 0, 8, null);
        a.expect(emp.length).toBe(10 * 16 * 8);
        a.expect(emp.every((v) => v === 0)).toBe(true);
    });

    t.it("rejects bad dimensions, overflow outDim/float32, non-finite inputs, strict opts, hostile detach, and SAB", (a) => {
        const v = new Float32Array(16);
        a.expect(() => muveraEncode()).toThrow(/expected/i);
        a.expect(() => muveraEncode(v, 1, 16, undefined, 1)).toThrow(/expected/i);
        a.expect(() => muveraEncode(v, -1, 16)).toThrow(RangeError);
        a.expect(() => muveraEncode(v, 1.5, 16)).toThrow(RangeError);
        a.expect(() => muveraEncode(v, 2, 0)).toThrow(RangeError);
        a.expect(() => muveraEncode(v, 1, 65537)).toThrow(RangeError);
        a.expect(() => muveraEncode(v, 2, 7)).toThrow(/length/i);
        a.expect(() => muveraEncode(v, 0, 8)).toThrow(/length/i);
        a.expect(() => muveraEncode(v, 1, 16, { reps: 0 })).toThrow(RangeError);
        a.expect(() => muveraEncode(v, 1, 16, { reps: 1.5 })).toThrow(RangeError);
        a.expect(() => muveraEncode(v, 1, 16, { kSim: 11 })).toThrow(RangeError);
        a.expect(() => muveraEncode(v, 1, 16, { projDim: -1 })).toThrow(RangeError);
        a.expect(() => muveraEncode(v, 1, 16, { projDim: 17 })).toThrow(RangeError);
        a.expect(() => muveraEncode(new Float32Array(4096), 1, 4096, { reps: 16, kSim: 4 })).toThrow(/65536/);
        a.expect(() => muveraEncode(new Float32Array(300), 1, 300, { reps: 16, kSim: 4 })).toThrow(/65536/);
        a.expect(() => muveraEncode(v, 1, 16, { bogus: 1 })).toThrow(/unknown option/i);
        a.expect(() => muveraEncode(v, 1, 16, { seed: -1 })).toThrow(RangeError);
        a.expect(() => muveraEncode(v, 1, 16, { seed: Number.MAX_SAFE_INTEGER + 1 })).toThrow(RangeError);
        const nv = new Float32Array(16);
        nv[3] = NaN;
        a.expect(() => muveraEncode(nv, 1, 16)).toThrow(/non-finite/i);
        nv[3] = -Infinity;
        a.expect(() => muveraEncode(nv, 1, 16)).toThrow(/non-finite/i);
        // float32 output overflow
        const fm = new Float32Array([3.4e38, 0, 3.4e38, 0]);
        a.expect(() => muveraEncode(fm, 2, 2, { reps: 1, kSim: 0, isQuery: true })).toThrow(/overflows float32/i);
        const hv = new Float32Array(16);
        a.expect(() => muveraEncode(hv, 1, 16, { get reps() { hv.buffer.transfer(); return 2; } })).toThrow(/detached/i);
        a.expect(() => muveraEncode(new Float32Array(new SharedArrayBuffer(64)), 1, 16)).toThrow(TypeError);
        a.expect(() => muveraEncode(new Float64Array(16), 1, 16)).toThrow(TypeError);
    });
});

m.run();

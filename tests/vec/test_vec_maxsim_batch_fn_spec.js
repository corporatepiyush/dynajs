// covers: contract dyna:vec.maxSimBatch -- maxSimBatch variable docs, subarrays, and validation
import { maxSim, maxSimBatch } from "dyna:vec";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:vec-maxsim-batch");

m.fn("maxSimBatch", (t) => {
    t.it("scores variable-length docs identically to maxSim including empty docs and subarrays", (a) => {
        const q = new Float32Array([1, 0, 0, 1]);
        const d0 = new Float32Array([0.5, 0, 0.2, 0.8]);
        const d2 = new Float32Array([0, 2, 3, 0, -1, -1]);
        const docs = new Float32Array(d0.length + d2.length + 2);
        docs.set([99], 0);
        docs.set(d0, 1);
        docs.set(d2, 1 + d0.length);
        const lens = new Uint32Array([99, 2, 0, 3, 99]);
        const got = maxSimBatch(q, docs.subarray(1, 1 + d0.length + d2.length), lens.subarray(1, 4), 2, 2);
        a.expect(got.length).toBe(3);
        a.expect(Math.abs(got[0] - maxSim(q, d0, 2, 2, 2)) < 1e-5).toBe(true);
        a.expect(got[1]).toBe(0);
        a.expect(Math.abs(got[2] - maxSim(q, d2, 2, 3, 2)) < 1e-5).toBe(true);
        a.expect(Array.from(maxSimBatch(q, new Float32Array(0), new Uint32Array([0, 0]), 2, 2))).toEqual([0, 0]);
        a.expect(maxSimBatch(q, new Float32Array(0), new Uint32Array(0), 2, 2).length).toBe(0);
    });

    t.it("rejects mismatch, docLens overflow, wrong types, detached, and SAB", (a) => {
        const q = new Float32Array(4), docs = new Float32Array(4);
        a.expect(() => maxSimBatch(q, docs, new Uint32Array([3]), 2, 2)).toThrow(RangeError);
        a.expect(() => maxSimBatch(new Float32Array(2), docs, new Uint32Array([2]), 2, 2)).toThrow(RangeError);
        a.expect(() => maxSimBatch(q, docs, new Int32Array([2]), 2, 2)).toThrow(TypeError);
        const detF = new Float32Array(4); detF.buffer.transfer();
        const detU = new Uint32Array(1); detU.buffer.transfer();
        a.expect(() => maxSimBatch(detF, docs, new Uint32Array([2]), 2, 2)).toThrow(TypeError);
        a.expect(() => maxSimBatch(q, detF, new Uint32Array([2]), 2, 2)).toThrow(TypeError);
        a.expect(() => maxSimBatch(q, docs, detU, 2, 2)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(16);
        a.expect(() => maxSimBatch(new Float32Array(sab), docs, new Uint32Array([2]), 2, 2)).toThrow(TypeError);
        a.expect(() => maxSimBatch(q, new Float32Array(sab), new Uint32Array([2]), 2, 2)).toThrow(TypeError);
        a.expect(() => maxSimBatch(q, docs, new Uint32Array(sab), 2, 2)).toThrow(TypeError);
    });
});

m.run();

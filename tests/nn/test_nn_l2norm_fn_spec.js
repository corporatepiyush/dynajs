// covers: contract dyna:nn.l2norm
import { l2norm } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-l2norm");

m.fn("l2norm", (t) => {
    t.it("normalizes rows to unit length, handles zero row and propagates NaN without amplifying", (a) => {
        const x = new Float32Array([3, 4, 0, 0, 1, 2, 2, 0]);
        a.expect(l2norm(x, 2, 4, 1e-12)).toBe(x);
        a.expect(Math.abs(x[0] - 0.6) < 1e-5 && Math.abs(x[1] - 0.8) < 1e-5).toBe(true);
        const norm1 = Math.hypot(x[4], x[5], x[6], x[7]);
        a.expect(Math.abs(norm1 - 1) < 1e-5).toBe(true);

        const z = new Float32Array([0, 0, 0]);
        l2norm(z, 1, 3, 1e-6);
        a.expect(Array.from(z)).toEqual([0, 0, 0]);

        const nanRow = new Float32Array([1, NaN, 2]);
        l2norm(nanRow, 1, 3, 1e-12);
        a.expect(Number.isNaN(nanRow[0]) && Number.isNaN(nanRow[1]) && Number.isNaN(nanRow[2])).toBe(true);

        for (const cols of [1, 7, 16, 33]) {
            const v = Float32Array.from({ length: cols }, (_, i) => i + 1);
            l2norm(v, 1, cols);
            let s = 0;
            for (let i = 0; i < cols; i++) s += v[i] * v[i];
            a.expect(Math.abs(Math.sqrt(s) - 1) < 1e-4).toBe(true);
        }
        const pad = new Float32Array(5);
        pad.subarray(1, 5).set([3, 4, 0, 0]);
        l2norm(pad.subarray(1, 5), 1, 4);
        a.expect(Math.abs(pad[1] - 0.6) < 1e-5 && Math.abs(pad[2] - 0.8) < 1e-5).toBe(true);
    });

    t.it("rejects bad eps (incl. f32 underflow), length mismatch, detached, immutable, and SAB", (a) => {
        const x = new Float32Array(6);
        a.expect(() => l2norm(x, 2, 3, 0)).toThrow(RangeError);
        a.expect(() => l2norm(x, 2, 3, -1)).toThrow(RangeError);
        a.expect(() => l2norm(x, 2, 3, 1e-46)).toThrow(RangeError);
        a.expect(() => l2norm(x, 2, 3, Number.MIN_VALUE)).toThrow(RangeError);
        a.expect(() => l2norm(x, 2, 3, Infinity)).toThrow(RangeError);
        a.expect(() => l2norm(x, 2, 4)).toThrow(RangeError);
        const det = new Float32Array(6);
        det.buffer.transfer();
        a.expect(() => l2norm(det, 2, 3)).toThrow(TypeError);
        const imm = new Float32Array(new ArrayBuffer(24).transferToImmutable());
        a.expect(() => l2norm(imm, 2, 3)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(24);
        a.expect(() => l2norm(new Float32Array(sab), 2, 3)).toThrow(TypeError);
    });
});

m.run();

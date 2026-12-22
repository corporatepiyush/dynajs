// covers: contract dyna:nn.poolMean
import { poolMean } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-pool-mean");

m.fn("poolMean", (t) => {
    t.it("computes exact masked mean pooling with optional ldx", (a) => {
        const x = new Float32Array([
            1, 2, 3, 99,
            5, 6, 7, 99,
            9, 10, 11, 99,
        ]);
        const out = new Float32Array(3);
        a.expect(poolMean(out, x, 3, 3, new Uint8Array([1, 0, 2]), 4)).toBe(out);
        a.expect(out).toBeAllClose(new Float32Array([5, 6, 7]), 1e-6, 1e-6);

        const outZero = new Float32Array(3).fill(42);
        poolMean(outZero, x, 3, 3, new Uint8Array([0, 0, 0]), 4);
        a.expect(Array.from(outZero)).toEqual([0, 0, 0]);

        const unmasked = new Float32Array([1, 2, 3, 4, 5, 6]);
        const ou = new Float32Array(3);
        poolMean(ou, unmasked, 2, 3);
        a.expect(ou).toBeAllClose(new Float32Array([2.5, 3.5, 4.5]), 1e-6, 1e-6);

        const withNan = new Float32Array([1, 2, NaN, NaN, 5, 6]);
        const on = new Float32Array(2);
        poolMean(on, withNan, 3, 2, new Uint8Array([1, 0, 1]));
        a.expect(on).toBeAllClose(new Float32Array([3, 4]), 1e-6, 1e-6);

        const tail = Float32Array.from({ length: 2 * 17 }, (_, i) => i);
        const ot = new Float32Array(17);
        poolMean(ot, tail, 2, 17);
        a.expect(ot).toBeAllClose(Float32Array.from({ length: 17 }, (_, d) => d + 8.5), 1e-5, 1e-5);
    });

    t.it("rejects overlap, length mismatch, bad ldx, detached, immutable, and SAB", (a) => {
        const x = new Float32Array(6), o = new Float32Array(3);
        a.expect(() => poolMean(o, x, 2, 3, new Uint8Array(1))).toThrow(RangeError);
        a.expect(() => poolMean(o, x, 2, 3, null, 2)).toThrow(RangeError);
        a.expect(() => poolMean(x.subarray(0, 3), x, 2, 3)).toThrow(RangeError);
        const det = new Float32Array(3);
        det.buffer.transfer();
        a.expect(() => poolMean(det, x, 2, 3)).toThrow(TypeError);
        const imm = new Float32Array(new ArrayBuffer(12).transferToImmutable());
        a.expect(() => poolMean(imm, x, 2, 3)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(12);
        a.expect(() => poolMean(new Float32Array(sab), x, 2, 3)).toThrow(TypeError);
    });
});

m.run();

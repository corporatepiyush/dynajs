// covers: contract dyna:nn.Tensor dyna:mathx.NDArray -- Tensor.fromNDArray interop across dtypes, strides, and errors
import { Tensor } from "dyna:nn";
import { NDArray } from "dyna:mathx";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-from-ndarray");

m.fn("Tensor.fromNDArray", (t) => {
    t.it("copies contiguous, transposed, negative-stride, broadcast, 0-d, empty, and all 9 NDTypes", (a) => {
        const f32 = new NDArray(new Float32Array([1, 2, 3, 4, 5, 6]), [2, 3]);
        const tf = Tensor.fromNDArray(f32);
        a.expect(tf.dtype).toBe("f32");
        a.expect(tf.shape).toEqual([2, 3]);
        a.expect(Array.from(tf.toFloat32Array())).toEqual([1, 2, 3, 4, 5, 6]);
        f32.toTypedArray()[0] = 999; // mutation independence
        a.expect(tf.toFloat32Array()[0]).toBe(1);
        tf.close();

        // Lossless defaults for f16, bf16, i8
        const f16 = new NDArray(new Float16Array([1.5, -2.5, 3, 4]), [2, 2]);
        const tf16 = Tensor.fromNDArray(f16);
        a.expect(tf16.dtype).toBe("f16");
        a.expect(Array.from(tf16.toFloat32Array())).toEqual([1.5, -2.5, 3, 4]);
        tf16.close();

        const bf16 = new NDArray(new Uint16Array([0x3f80, 0x4000]), [2], { dtype: "bfloat16" });
        const tbf = Tensor.fromNDArray(bf16);
        a.expect(tbf.dtype).toBe("bf16");
        a.expect(Array.from(tbf.toFloat32Array())).toEqual([1, 2]);
        tbf.close();

        const i8 = new NDArray(new Int8Array([-128, 0, 127]), [3]);
        const ti8 = Tensor.fromNDArray(i8);
        a.expect(ti8.dtype).toBe("i8");
        a.expect(Array.from(ti8.toFloat32Array())).toEqual([-128, 0, 127]);
        ti8.close();

        // Widening/converting from f64, i32, i16, u8, bool
        for (const [nd, want] of [
            [new NDArray(new Float64Array([1.25, -2.5]), [2]), [1.25, -2.5]],
            [new NDArray(new Int32Array([-10, 20]), [2]), [-10, 20]],
            [new NDArray(new Int16Array([-3, 7]), [2]), [-3, 7]],
            [new NDArray(new Uint8Array([0, 255]), [2]), [0, 255]],
            [new NDArray(new Uint8Array([0, 1, 1]), [3], { dtype: "bool" }), [0, 1, 1]],
        ]) {
            const tr = Tensor.fromNDArray(nd);
            a.expect(tr.dtype).toBe("f32");
            a.expect(Array.from(tr.toFloat32Array())).toEqual(want);
            tr.close();
        }

        // Non-0/1 bool bytes normalize to 0/1 like NDArray
        const rawBool = new NDArray(new Uint8Array([2, 5, 0]), [3], { dtype: "bool" });
        const tbool = Tensor.fromNDArray(rawBool);
        a.expect(tbool.dtype).toBe("f32");
        a.expect(Array.from(tbool.toFloat32Array())).toEqual([1, 1, 0]);
        tbool.close();

        // Contiguous slice with offset != 0 and NDArray backed by raw ArrayBuffer
        const base = new NDArray(new Float32Array([1, 2, 3, 4, 5, 6]), [2, 3]);
        const offView = Tensor.fromNDArray(base.slice([1]));
        a.expect(offView.shape).toEqual([1, 3]);
        a.expect(Array.from(offView.toFloat32Array())).toEqual([4, 5, 6]);
        offView.close();

        const rawAb = new Float32Array([10, 20, 30, 40]).buffer;
        const fromAb = Tensor.fromNDArray(new NDArray(rawAb, [2, 2], { dtype: "float32" }));
        a.expect(Array.from(fromAb.toFloat32Array())).toEqual([10, 20, 30, 40]);
        fromAb.close();

        // Special float values across f64/f16/bf16 and int32 precision edge
        const sp64 = Tensor.fromNDArray(new NDArray(new Float64Array([NaN, Infinity, -Infinity, -0]), [4]));
        const spVals = sp64.toFloat32Array();
        a.expect(Number.isNaN(spVals[0])).toBe(true);
        a.expect(spVals[1]).toBe(Infinity);
        a.expect(spVals[2]).toBe(-Infinity);
        a.expect(Object.is(spVals[3], -0)).toBe(true);
        sp64.close();

        const sp16 = Tensor.fromNDArray(new NDArray(new Float16Array([NaN, Infinity, -Infinity, -0, 6e-8]), [5]));
        const sp16v = sp16.toFloat32Array();
        a.expect(Number.isNaN(sp16v[0])).toBe(true);
        a.expect(sp16v[1]).toBe(Infinity);
        a.expect(sp16v[2]).toBe(-Infinity);
        a.expect(Object.is(sp16v[3], -0)).toBe(true);
        a.expect(sp16v[4] > 0 && sp16v[4] < 1e-6).toBe(true);
        sp16.close();

        const i32edge = Tensor.fromNDArray(new NDArray(new Int32Array([16777217, 2147483647]), [2]));
        a.expect(i32edge.toFloat32Array()[0]).toBe(16777216);
        a.expect(i32edge.toFloat32Array()[1]).toBe(2147483648);
        i32edge.close();

        // Transposed, negative-stride reversed, 0-stride broadcast, 0-d scalar, empty
        const tt = Tensor.fromNDArray(base.T);
        a.expect(tt.shape).toEqual([3, 2]);
        a.expect(Array.from(tt.toFloat32Array())).toEqual([1, 4, 2, 5, 3, 6]);
        tt.close();

        const rev = base.slice(null, [null, null, -1]);
        const trev = Tensor.fromNDArray(rev);
        a.expect(Array.from(trev.toFloat32Array())).toEqual([3, 2, 1, 6, 5, 4]);
        trev.close();

        const bc = new NDArray(new Float32Array([7, 8])).broadcastTo([2, 2]);
        const tbc = Tensor.fromNDArray(bc);
        a.expect(Array.from(tbc.toFloat32Array())).toEqual([7, 8, 7, 8]);
        tbc.close();

        const s0 = new NDArray(42);
        const ts0 = Tensor.fromNDArray(s0);
        a.expect(ts0.shape).toEqual([]);
        a.expect(Array.from(ts0.toFloat32Array())).toEqual([42]);
        ts0.close();

        const emp = NDArray.zeros([0, 3], "float32");
        const te = Tensor.fromNDArray(emp);
        a.expect(te.shape).toEqual([0, 3]);
        a.expect(te.size).toBe(0);
        te.close();

        const empQ = NDArray.zeros([0, 32], "float32");
        for (const qdt of ["q8_0", "q4_0"]) {
            const qe = Tensor.fromNDArray(empQ, qdt);
            a.expect(qe.shape).toEqual([0, 32]);
            a.expect(qe.size).toBe(0);
            qe.close();
        }

        // Explicit q8_0 / q4_0 / f16 / i8 conversion
        const qsrc = new NDArray(Float32Array.from({ length: 32 }, (_, i) => i - 16), [32]);
        for (const qdt of ["q8_0", "q4_0"]) {
            const qt = Tensor.fromNDArray(qsrc, qdt);
            a.expect(qt.dtype).toBe(qdt);
            a.expect(qt.toFloat32Array().length).toBe(32);
            qt.close();
        }
        const ti8c = Tensor.fromNDArray(new NDArray(new Float64Array([-200, 2.6, 200, NaN])), "i8");
        a.expect(Array.from(ti8c.toFloat32Array())).toEqual([-128, 3, 127, 0]);
        ti8c.close();
    });

    t.it("rejects non-NDArray, detached, shrunk resizable, SAB, bad dtype, and bad quantized inputs", (a) => {
        a.expect(() => Tensor.fromNDArray()).toThrow(/expected/i);
        a.expect(() => Tensor.fromNDArray([1, 2, 3])).toThrow(TypeError);
        a.expect(() => Tensor.fromNDArray(new Float32Array(3))).toThrow(TypeError);
        a.expect(() => Tensor.fromNDArray(new NDArray([1, 2]), "bad")).toThrow(RangeError);
        a.expect(() => Tensor.fromNDArray(new NDArray([1, 2]), 123)).toThrow(TypeError);
        a.expect(() => Tensor.fromNDArray(new NDArray([1, 2]), null)).toThrow(TypeError);
        a.expect(() => Tensor.fromNDArray(new NDArray([1, 2, 3]), "q8_0")).toThrow(RangeError);
        a.expect(() => Tensor.fromNDArray(new NDArray([1, 2, 3]), "q4_0")).toThrow(RangeError);
        a.expect(() => Tensor.fromNDArray(new NDArray(1), "q8_0")).toThrow(RangeError);
        const nan32 = new Float32Array(32); nan32[5] = NaN;
        a.expect(() => Tensor.fromNDArray(new NDArray(nan32), "q8_0")).toThrow(/NaN/i);
        const det = new Float32Array(4);
        const ndDet = new NDArray(det, [2, 2]);
        det.buffer.transfer();
        a.expect(() => Tensor.fromNDArray(ndDet)).toThrow(/detached/i);
        const rab = new ArrayBuffer(16, { maxByteLength: 32 });
        const ndRab = new NDArray(new Float32Array(rab), [4]);
        rab.resize(8);
        a.expect(() => Tensor.fromNDArray(ndRab)).toThrow();
        const sab = new SharedArrayBuffer(16);
        a.expect(() => Tensor.fromNDArray(new NDArray(new Float32Array(sab), [4]))).toThrow(/SharedArrayBuffer/i);
    });
});

m.run();

// covers: contract dyna:mathx.NDArray dyna:nn.Tensor -- NDArray.fromTensor interop across dtypes, quant, and errors
import { NDArray } from "dyna:mathx";
import { Tensor, matmulInto } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:mathx-from-tensor");

m.fn("NDArray.fromTensor", (t) => {
    t.it("preserves lossless dtypes, dequantizes q8_0/q4_0, converts to all 9 NDTypes, and decouples lifetime", async (a) => {
        const tf = Tensor.from(new Float32Array([1, 2, 3, 4]), [2, 2], "f32");
        const nd = NDArray.fromTensor(tf);
        a.expect(nd.dtype).toBe("float32");
        a.expect(nd.shape).toEqual([2, 2]);
        a.expect(Array.from(nd.toTypedArray())).toEqual([1, 2, 3, 4]);
        tf.close();
        a.expect(Array.from(nd.toTypedArray())).toEqual([1, 2, 3, 4]); // survives close

        for (const [tdt, ndt, valsIn, wantRaw] of [
            ["f16", "float16", [1.5, -2, 3, 4], [1.5, -2, 3, 4]],
            ["bf16", "bfloat16", [1, -2, 3, 4], [0x3f80, 0xc000, 0x4040, 0x4080]],
            ["i8", "int8", [-128, -2, 3, 127], [-128, -2, 3, 127]],
        ]) {
            const tt = Tensor.from(valsIn, [2, 2], tdt);
            const nn = NDArray.fromTensor(tt);
            a.expect(nn.dtype).toBe(ndt);
            a.expect(nn.shape).toEqual([2, 2]);
            a.expect(Array.from(nn.toTypedArray()).map(Number)).toEqual(wantRaw);
            tt.close();
        }

        const vals = Float32Array.from({ length: 32 }, (_, i) => i - 16);
        for (const qdt of ["q8_0", "q4_0"]) {
            const qt = Tensor.from(vals, [32], qdt);
            const qn = NDArray.fromTensor(qt);
            a.expect(qn.dtype).toBe("float32");
            a.expect(qn.toTypedArray()).toBeAllClose(qt.toFloat32Array(), 1e-5, 1e-5);
            const qd = NDArray.fromTensor(qt, "float64");
            a.expect(qd.dtype).toBe("float64");
            a.expect(qd.toTypedArray().length).toBe(32);
            qt.close();
        }

        const src = Tensor.from([0, -200, 2.6, 200], [4], "f32");
        for (const [ndt, want] of [
            ["float64", [0, -200, 2.6, 200]],
            ["int32", [0, -200, 2, 200]],
            ["int16", [0, -200, 2, 200]],
            ["int8", [0, -128, 2, 127]],
            ["uint8", [0, 0, 2, 200]],
            ["bool", [0, 1, 1, 1]],
        ]) {
            const conv = NDArray.fromTensor(src, ndt);
            a.expect(conv.dtype).toBe(ndt);
            for (let i = 0; i < 4; i++)
                a.expect(Math.abs(Number(conv.toTypedArray()[i]) - want[i]) < 1e-4).toBe(true);
        }
        src.close();

        // Truncation matches NDArray.from/dyn_nd_store (toward zero, not ties-to-even)
        const trc = Tensor.from([2.5, -2.5, 2.9, -2.9], [4], "f32");
        a.expect(Array.from(NDArray.fromTensor(trc, "int32").toTypedArray())).toEqual([2, -2, 2, -2]);
        trc.close();

        // null dtype defaults to lossless dtype
        const nl = Tensor.from([1, 2], [2], "f16");
        a.expect(NDArray.fromTensor(nl, null).dtype).toBe("float16");
        nl.close();

        // Empty tensor with huge non-zero dims must not trigger signed int64 stride overflow
        const hugeEmp = new Tensor([0, 2147483647, 2147483647, 2147483647], "f32");
        const hugeNd = NDArray.fromTensor(hugeEmp);
        a.expect(hugeNd.shape).toEqual([0, 2147483647, 2147483647, 2147483647]);
        a.expect(hugeNd.size).toBe(0);
        hugeEmp.close();

        const s0 = Tensor.from([9], [], "f32");
        const n0 = NDArray.fromTensor(s0);
        a.expect(n0.shape).toEqual([]);
        a.expect(n0.toTypedArray()[0]).toBe(9);
        s0.close();

        const emp = new Tensor([0, 3], "f32");
        const ne = NDArray.fromTensor(emp);
        a.expect(ne.shape).toEqual([0, 3]);
        a.expect(ne.size).toBe(0);
        emp.close();

        // Check nan/inf clamping and boundary floats on integer/bool target dtypes
        const spec = Tensor.from([NaN, Infinity, -Infinity, 2147483520.0, 2147483648.0, -2147483648.0], [6], "f32");
        a.expect(Array.from(NDArray.fromTensor(spec, "int32").toTypedArray())).toEqual([0, 2147483647, -2147483648, 2147483520, 2147483647, -2147483648]);
        a.expect(Array.from(NDArray.fromTensor(spec, "uint8").toTypedArray())).toEqual([0, 255, 0, 255, 255, 0]);
        a.expect(Array.from(NDArray.fromTensor(spec, "bool").toTypedArray())).toEqual([0, 1, 1, 1, 1, 1]);
        spec.close();

        // In-flight writer rejection
        const a1 = Tensor.from(new Float32Array(512 * 512), [512, 512], "f32");
        const b1 = Tensor.from(new Float32Array(512 * 512), [512, 512], "f32");
        const out = new Tensor([512, 512], "f32");
        const p = matmulInto(out, a1, b1);
        let threwWrite = false;
        try {
            NDArray.fromTensor(out);
        } catch (err) {
            threwWrite = err instanceof TypeError && /in-flight/i.test(String(err.message));
        }
        await p;
        a.expect(threwWrite).toBe(true);
        a.expect(NDArray.fromTensor(out).shape).toEqual([512, 512]);
        a1.close(); b1.close(); out.close();
    });

    t.it("rejects non-Tensor, closed Tensor, bad dtype, and missing args", (a) => {
        a.expect(() => NDArray.fromTensor()).toThrow(/expected/i);
        a.expect(() => NDArray.fromTensor([1, 2, 3])).toThrow(TypeError);
        const closed = Tensor.from([1, 2], [2]);
        closed.close();
        a.expect(() => NDArray.fromTensor(closed)).toThrow(TypeError);
        const live = Tensor.from([1, 2], [2]);
        a.expect(() => NDArray.fromTensor(live, "bogus")).toThrow(TypeError);
        live.close();
    });
});

m.run();

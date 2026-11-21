// covers: contract dyna:nn.Tensor c:src/modules/nn/nn-module.c -- Tensor construction, copy in/out, limits and hostile arguments
// flags: --test-hooks
// Tensor owns its memory (no view of a JS buffer is kept), so every conversion happens on the calling thread
// before any compute starts. Hostile shapes, dtypes and values (getters, Proxies, valueOf, NUL, detached and
// resized buffers) must end in a TypeError or RangeError and leave no half-built tensor behind.
import { suite } from "../lib/kit.js";
import { Tensor, dequantize, loadSafetensors, matmul, quantize } from "dyna:nn";
import * as file from "dyna:file";

const t = suite("test_nn_tensor");

t.test("zeros, shape, dtype, size, byteLength", (a) => {
    const x = new Tensor([2, 3, 4]);
    a.eq(x.dtype, "f32");
    a.deep(x.shape, [2, 3, 4]);
    a.eq(x.size, 24);
    a.eq(x.byteLength, 96);
    a.ok(x.shape !== x.shape, "shape is a fresh array on every read");
    a.ok(x.toFloat32Array().every((v) => v === 0));
    for (const [dt, bytes] of [["f16", 48], ["bf16", 48], ["i8", 24], ["f32", 96]]) a.eq(new Tensor([2, 3, 4], dt).byteLength, bytes, dt);
    a.eq(new Tensor([64], "q8_0").byteLength, 68);
    a.eq(new Tensor([2, 64], "q4_0").byteLength, 72);
    a.eq(new Tensor([]).size, 1, "rank 0 holds one element");
    a.eq(new Tensor([0, 5]).byteLength, 0);
    a.eq(new Tensor([5, 0]).toFloat32Array().length, 0);
});

t.test("from: values convert to the dtype", (a) => {
    const f = Tensor.from([1.5, -2, 0.1], undefined, "f32").toFloat32Array();
    a.deep(Array.from(f), [1.5, -2, Math.fround(0.1)]);
    a.deep(Array.from(Tensor.from(Float64Array.of(1 / 3, 1e40, -1e40)).toFloat32Array()), [Math.fround(1 / 3), Infinity, -Infinity]);
    a.deep(Array.from(Tensor.from(Int8Array.of(-128, 127, 5), [3], "i8").toFloat32Array()), [-128, 127, 5]);
    a.deep(Array.from(Tensor.from([300, -300, NaN, 1.5, 2.5, -0.5], [6], "i8").toFloat32Array()), [127, -128, 0, 2, 2, 0]);
    a.deep(Array.from(Tensor.from([1, 65504, 65520, 1e-8, 2 ** -24], [5], "f16").toFloat32Array()), [1, 65504, Infinity, 0, 2 ** -24]);
    a.deep(Array.from(Tensor.from([1, 3.140625, 1.00390625], [3], "bf16").toFloat32Array()), [1, 3.140625, 1]);
    a.eq(Tensor.from([1e39], [1], "bf16").toFloat32Array()[0], Infinity, "1e39 overflows f32 before bf16");
    a.eq(Tensor.from([3.3e38], [1], "bf16").toFloat32Array()[0], 3.2964854295465914e38, "bf16 keeps the f32 range");
    for (const Ctor of [Int16Array, Uint16Array, Int32Array, Uint32Array, Uint8Array, Float32Array, Float64Array]) a.deep(Array.from(Tensor.from(Ctor.of(1, 2, 3)).toFloat32Array()), [1, 2, 3], Ctor.name);
    if (typeof Float16Array === "function") a.deep(Array.from(Tensor.from(Float16Array.of(0.5, -2)).toFloat32Array()), [0.5, -2]);
    const sub = new Float32Array([9, 9, 1, 2, 3, 9]).subarray(2, 5);
    a.deep(Array.from(Tensor.from(sub).toFloat32Array()), [1, 2, 3], "a subarray view starts at its own offset");
    a.deep(Tensor.from([1, 2, 3, 4, 5, 6], [2, 3]).shape, [2, 3]);
});

t.test("from: shape and values errors", (a) => {
    a.throws(() => Tensor.from([1, 2, 3], [2, 2]), RangeError, "shape holds 4 elements but values has 3");
    a.throws(() => Tensor.from([1, "2", 3]), TypeError, "a string element");
    a.throws(() => Tensor.from([1, { valueOf() { throw new Error("must not run"); } }]), TypeError, "valueOf of an element is never called");
    a.throws(() => Tensor.from([1n]), TypeError, "BigInt element");
    a.throws(() => Tensor.from(BigInt64Array.of(1n)), TypeError, "BigInt64Array");
    a.throws(() => Tensor.from(new Uint8ClampedArray(2)), TypeError, "Uint8ClampedArray");
    a.throws(() => Tensor.from(5), TypeError);
    a.throws(() => Tensor.from(undefined), TypeError);
    a.throws(() => Tensor.from(null), TypeError);
    a.throws(() => Tensor.from(() => 1), TypeError);
    a.throws(() => Tensor.from([1], [1], "f64"), RangeError, "unknown dtype");
    a.throws(() => Tensor.from([1], [1], { toString() { return "f32"; } }), TypeError, "dtype object with toString");
    a.throws(() => Tensor.from([1], [1], "f32\0"), RangeError, "NUL in dtype");
    a.throws(() => Tensor.from([1], [1], "f3\u00002"), RangeError);
    a.throws(() => Tensor.from(new Float32Array(31), [31], "q8_0"), RangeError, "q8_0 needs a multiple of 32");
    a.throws(() => Tensor.from(new Float32Array(32).fill(NaN), [32], "q8_0"), RangeError, "NaN quantize");
    a.throws(() => Tensor.from(new Float32Array(32).fill(Infinity), [32], "q4_0"), RangeError, "Infinity quantize");
    a.throws(() => Tensor.from(new Float32Array(32).fill(1e30), [32], "q8_0"), RangeError, "scale overflow");
    const ab = new ArrayBuffer(16);
    const view = new Float32Array(ab);
    ab.transfer();
    a.throws(() => Tensor.from(view), TypeError, "detached buffer");
    const rab = new ArrayBuffer(16, { maxByteLength: 64 });
    const rv = new Float32Array(rab, 8);
    rab.resize(4);
    a.throws(() => Tensor.from(rv), TypeError, "view out of bounds after resize");
    const arr = [1, 2, 3];
    Object.defineProperty(arr, 1, { get() { arr.length = 0; return 5; } });
    a.throws(() => Tensor.from(arr), TypeError, "an element getter that empties the array: the next index is a hole");
});

t.test("hostile shape arguments", (a) => {
    a.throws(() => new Tensor(), TypeError);
    a.throws(() => new Tensor(5), TypeError);
    a.throws(() => new Tensor("ab"), TypeError);
    a.throws(() => new Tensor(null), TypeError);
    a.throws(() => new Tensor([1.5]), RangeError);
    a.throws(() => new Tensor([-1]), RangeError);
    a.throws(() => new Tensor([NaN]), RangeError);
    a.throws(() => new Tensor([Infinity]), RangeError);
    a.throws(() => new Tensor([2 ** 31]), RangeError, "max+1 dimension");
    a.throws(() => new Tensor(["2"]), TypeError);
    a.throws(() => new Tensor([{ valueOf() { throw new Error("must not run"); } }]), TypeError);
    a.throws(() => new Tensor(new Array(9).fill(1)), RangeError, "rank 9");
    a.eq(new Tensor(new Array(8).fill(1)).size, 1, "rank 8");
    a.throws(() => new Tensor([2 ** 31 - 1, 2 ** 31 - 1]), RangeError, "product beyond the 4 GiB limit");
    a.throws(() => new Tensor([2 ** 20, 2 ** 20]), RangeError, "4 TiB");
    a.throws(() => new Tensor([2 ** 30 + 1]), RangeError, "just above 4 GiB of f32");
    const lenGetter = { get length() { return 2; }, 0: 3, 1: 4 };
    a.deep(new Tensor(lenGetter).shape, [3, 4], "array-like shape objects are read through length and indexes");
    a.throws(() => new Tensor({ get length() { throw new SyntaxError("boom"); } }), SyntaxError, "getter exceptions propagate");
    a.throws(() => new Tensor(new Proxy([1, 2], { get(t_, k) { if (k === "1") throw new URIError("proxy"); return Reflect.get(t_, k); } })), URIError);
    a.throws(() => new Tensor({ length: 2 ** 40 }), RangeError, "huge length");
    a.throws(() => new Tensor({ length: -1 }), RangeError);
    a.throws(() => new Tensor([1], new String("f32")), TypeError, "boxed string dtype");
    a.throws(() => new Tensor([1], 5), TypeError);
    a.throws(() => new Tensor([32], "q8_1"), RangeError);
    a.throws(() => Tensor([1]), TypeError, "constructor needs new");
});

t.test("a scale below f16 flushes the block to zeros", (a) => {
    for (const fmt of ["q8_0", "q4_0"]) {
        const z = Tensor.from(new Float32Array(32).fill(1e-38), [32], fmt);
        a.ok(z.toFloat32Array().every((v) => v === 0), fmt + " tiny block dequantizes to zeros");
        const e = Tensor.from(Float32Array.from({ length: 32 }, (_, i) => (i + 1) * 1e-9), [32], fmt);
        a.ok(e.toFloat32Array().every((v) => v === 0), fmt + " 1e-9 block dequantizes to zeros");
    }
});

t.test("fromBytes and toBytes round trip raw storage", (a) => {
    const src = Tensor.from(Float32Array.from({ length: 96 }, (_, i) => Math.sin(i) * 3), [3, 32], "q8_0");
    const bytes = src.toBytes();
    a.eq(bytes.length, 102);
    const back = Tensor.fromBytes(bytes, [3, 32], "q8_0");
    a.deep(Array.from(back.toBytes()), Array.from(bytes));
    a.deep(Array.from(back.toFloat32Array()), Array.from(src.toFloat32Array()));
    a.throws(() => Tensor.fromBytes(bytes.subarray(1), [3, 32], "q8_0"), RangeError, "short");
    a.throws(() => Tensor.fromBytes(new Uint8Array(103), [3, 32], "q8_0"), RangeError, "long");
    a.throws(() => Tensor.fromBytes(new Float32Array(3), [3], "f32"), TypeError, "not a Uint8Array");
    a.throws(() => Tensor.fromBytes(new Uint8Array(4), [1]), TypeError, "dtype required");
    a.eq(Tensor.fromBytes(new Uint8Array(0), [0], "f32").size, 0);
    a.deep(Array.from(Tensor.fromBytes(new Uint8Array([0x00, 0x3c, 0x00, 0xc0]), [2], "f16").toFloat32Array()), [1, -2]);
    a.deep(Array.from(Tensor.fromBytes(new Uint8Array([0x80, 0x3f, 0x00, 0xc0]), [2], "bf16").toFloat32Array()), [1, -2]);
    const t4 = Tensor.from(Float32Array.from({ length: 32 }, (_, i) => i - 16), [32], "q4_0");
    a.eq(t4.toBytes().length, 18);
    a.eq(t4.toBytes()[0] | (t4.toBytes()[1] << 8), 0x4000, "q4_0 scale is the f16 of 2");
});

t.test("quantize and dequantize round trip within the format bound", async (a) => {
    const n = 32 * 40;
    const x = Float32Array.from({ length: n }, (_, i) => Math.sin(i * 0.37) * (1 + (i % 7)));
    const src = Tensor.from(x, [40, 32]);
    for (const [fmt, bound] of [["q8_0", (m) => m / 127 * 0.57 + 1e-6], ["q4_0", (m) => m / 8 * 1.02 + 1e-6]]) {
        const q = await quantize(src, fmt);
        a.eq(q.dtype, fmt);
        a.deep(q.shape, [40, 32]);
        const y = (await dequantize(q)).toFloat32Array();
        let worst = 0;
        for (let b = 0; b < 40; b++) {
            let m = 0;
            for (let j = 0; j < 32; j++) m = Math.max(m, Math.abs(x[b * 32 + j]));
            for (let j = 0; j < 32; j++) worst = Math.max(worst, Math.abs(x[b * 32 + j] - y[b * 32 + j]) - bound(m));
        }
        a.ok(worst <= 0, fmt + " error bound exceeded by " + worst);
    }
    const h = Tensor.from(x, [40, 32], "f16");
    a.eq((await quantize(h, "q8_0")).dtype, "q8_0", "f16 source");
    a.eq((await quantize(Tensor.from(x, [40, 32], "bf16"), "q4_0")).dtype, "q4_0", "bf16 source");
    a.eq((await dequantize(src)).dtype, "f32");
    a.deep(Array.from((await dequantize(h)).toFloat32Array()), Array.from(h.toFloat32Array()), "dequantize of f16 is the widening");
    await a.rejects(quantize(src, "q5_0"), RangeError);
    await a.rejects(quantize(src, "f32"), RangeError);
    await a.rejects(quantize(src), TypeError);
    await a.rejects(quantize(await quantize(src, "q8_0"), "q4_0"), TypeError, "re-quantizing a quantized tensor");
    await a.rejects(quantize({}, "q8_0"), TypeError);
    await a.rejects(quantize(), TypeError);
    await a.rejects(dequantize(), TypeError);
    await a.rejects(dequantize(new Float32Array(1)), TypeError);
    await a.rejects(quantize(Tensor.from(new Float32Array(33), [33]), "q8_0"), RangeError, "last dimension 33");
    await a.rejects(quantize(Tensor.from(Float32Array.of(...new Array(31).fill(1), NaN)), "q8_0"), RangeError, "NaN");
    await a.rejects(quantize(src, { toString() { return "q8_0"; } }), TypeError, "format object with toString");
});

t.test("close, closed and wrong receivers", (a) => {
    const x = new Tensor([4]);
    a.eq(x.closed, false);
    x.close();
    a.eq(x.closed, true);
    a.throws(() => x.toFloat32Array(), TypeError);
    a.throws(() => x.shape, TypeError);
    a.throws(() => Object.getOwnPropertyDescriptor(Tensor.prototype, "dtype").get.call({}), TypeError, "wrong receiver");
    a.throws(() => Tensor.prototype.toBytes.call(5), TypeError);
    a.ok(typeof Tensor.prototype[Symbol.dispose] === "function" || typeof Tensor.prototype.dispose === "function");
    class Sub extends Tensor {}
    const s = new Sub([2]);
    a.ok(s instanceof Sub && s.size === 2, "subclassing keeps the prototype chain");
});

t.test("many tensors free their memory", async (a) => {
    for (let i = 0; i < 300; i++) {
        const x = new Tensor([256, 256]);
        if (i % 50 === 0) gc();
        if (i === 299) a.eq(x.byteLength, 262144);
    }
    gc();
});

await t.test("safetensors data at a misaligned offset reads and computes like aligned data", async (a) => {
    const root = String(file.makeTempDir("nn_tensor_"));
    const n = 32, values = new Float32Array(n * n).map((_, i) => i - 20);
    const raw = new Uint8Array(values.buffer);
    const got = [];
    for (const rem of [0, 1, 2, 3]) {
        let h = JSON.stringify({ w: { dtype: "F32", shape: [n, n], data_offsets: [0, raw.length] } });
        while ((8 + h.length) % 4 !== rem) h += " ";
        const hb = new TextEncoder().encode(h), buf = new Uint8Array(8 + hb.length + raw.length);
        new DataView(buf.buffer).setUint32(0, hb.length, true);
        buf.set(hb, 8);
        buf.set(raw, 8 + hb.length);
        const path = root + "/misaligned_" + rem + ".safetensors";
        file.writeFile(path, buf);
        const st = await loadSafetensors(path);
        const w = st.get("w");
        got.push([Array.from(w.toFloat32Array()), Array.from((await matmul(w, w)).toFloat32Array()), Array.from((await quantize(w, "q8_0")).toBytes()), Array.from((await dequantize(w)).toFloat32Array())]);
        st.close();
    }
    for (let i = 1; i < 4; i++) a.deep(got[i], got[0], "offset remainder " + i);
    await a.rejects(loadSafetensors(root), Error);
    let msg = "";
    try { await loadSafetensors(root); } catch (e) { msg = e.message; }
    a.ok(/Is a directory/.test(msg), msg);
    file.removeAll(root);
});

await t.run();

// covers: contract dyna:nn.layernorm
import { layernorm } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-layernorm");

function refLayernorm(x, g, b, rows, cols, res = null, bias = null, eps = 1e-12) {
    const out = new Float32Array(rows * cols);
    for (let r = 0; r < rows; r++) {
        const tmp = new Float64Array(cols);
        let mean = 0;
        for (let c = 0; c < cols; c++) {
            const v = x[r * cols + c] + (bias ? bias[c] : 0) + (res ? res[r * cols + c] : 0);
            tmp[c] = v;
            mean += v;
        }
        mean /= cols;
        let var_ = 0;
        for (let c = 0; c < cols; c++) {
            const d = tmp[c] - mean;
            var_ += d * d;
        }
        const inv = 1 / Math.sqrt(var_ / cols + eps);
        for (let c = 0; c < cols; c++) {
            out[r * cols + c] = (tmp[c] - mean) * inv * g[c] + (b ? b[c] : 0);
        }
    }
    return out;
}

m.fn("layernorm", (t) => {
    t.it("matches reference with optional beta, res, bias, and in-place", (a) => {
        const rows = 3, cols = 13;
        const x = Float32Array.from({ length: rows * cols }, (_, i) => Math.sin(i * 0.7));
        const res = Float32Array.from({ length: rows * cols }, (_, i) => Math.cos(i * 0.3));
        const g = Float32Array.from({ length: cols }, (_, i) => 1 + i * 0.05);
        const b = Float32Array.from({ length: cols }, (_, i) => -0.5 + i * 0.1);
        const bias = Float32Array.from({ length: cols }, (_, i) => 0.1 * (i - 6));
        const out = new Float32Array(rows * cols);

        a.expect(layernorm(out, x, g, b, rows, cols, { res, bias, eps: 1e-5 })).toBe(out);
        a.expect(out).toBeAllClose(refLayernorm(x, g, b, rows, cols, res, bias, 1e-5), 1e-4, 1e-4);

        layernorm(out, x, g, null, rows, cols);
        a.expect(out).toBeAllClose(refLayernorm(x, g, null, rows, cols), 1e-4, 1e-4);

        const inp = Float32Array.from(x);
        layernorm(inp, inp, g, b, rows, cols, { res: inp, eps: 1e-5 });
        a.expect(inp).toBeAllClose(refLayernorm(x, g, b, rows, cols, x, null, 1e-5), 1e-4, 1e-4);
    });

    t.it("keeps getter-returned res and bias alive and detects detach during bias getter", (a) => {
        const rows = 2, cols = 4;
        const x = Float32Array.from([1, 2, 3, 4, -1, 0, 2, 5]);
        const g = Float32Array.from([1, 1, 1, 1]);
        const b = Float32Array.from([0, 0, 0, 0]);
        const out = new Float32Array(rows * cols);
        const resVals = Float32Array.from([0.5, -0.5, 1, -1, 2, 0, -2, 1]);
        const biasVals = Float32Array.from([0.25, -0.25, 0.5, -0.5]);
        layernorm(out, x, g, b, rows, cols, {
            get res() { return Float32Array.from(resVals); },
            get bias() { return Float32Array.from(biasVals); },
            eps: 1e-5,
        });
        a.expect(out).toBeAllClose(refLayernorm(x, g, b, rows, cols, resVals, biasVals, 1e-5), 1e-4, 1e-4);

        const ab = new ArrayBuffer(rows * cols * 4);
        const res = new Float32Array(ab);
        a.expect(() => layernorm(out, x, g, null, rows, cols, {
            res,
            get bias() {
                ab.transfer();
                return undefined;
            },
        })).toThrow(TypeError);
    });

    t.it("rejects unknown opts, bad eps, overlap, detached, immutable, and SAB", (a) => {
        const x = new Float32Array(8), g = new Float32Array(4), o = new Float32Array(8);
        a.expect(() => layernorm(o, x, g, null, 2, 4, { bogus: 1 })).toThrow(TypeError);
        a.expect(() => layernorm(o, x, g, null, 2, 4, { eps: 0 })).toThrow(RangeError);
        a.expect(() => layernorm(o, x, g, null, 2, 4, { eps: 1e-46 })).toThrow(RangeError);
        a.expect(() => layernorm(o, x, g, null, 2, 4, { eps: Number.MIN_VALUE })).toThrow(RangeError);
        a.expect(() => layernorm(o, x, g, null, 2, 4, { eps: Infinity })).toThrow(RangeError);
        a.expect(() => layernorm(o, x, g, new Float32Array(3), 2, 4)).toThrow(RangeError);
        const shared = new Float32Array(12);
        a.expect(() => layernorm(shared.subarray(0, 8), shared.subarray(4, 12), g, null, 2, 4)).toThrow(RangeError);
        a.expect(() => layernorm(shared.subarray(0, 8), x, shared.subarray(0, 4), null, 2, 4)).toThrow(RangeError);
        a.expect(() => layernorm(shared.subarray(0, 8), x, g, shared.subarray(0, 4), 2, 4)).toThrow(RangeError);
        a.expect(() => layernorm(shared.subarray(0, 8), x, g, null, 2, 4, { bias: shared.subarray(0, 4) })).toThrow(RangeError);
        a.expect(() => layernorm(shared.subarray(0, 8), x, g, null, 2, 4, { res: shared.subarray(4, 12) })).toThrow(RangeError);
        const det = new Float32Array(8);
        det.buffer.transfer();
        a.expect(() => layernorm(det, x, g, null, 2, 4)).toThrow(TypeError);
        const imm = new Float32Array(new ArrayBuffer(32).transferToImmutable());
        a.expect(() => layernorm(imm, x, g, null, 2, 4)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(32);
        a.expect(() => layernorm(new Float32Array(sab), x, g, null, 2, 4)).toThrow(TypeError);
    });
});

m.run();

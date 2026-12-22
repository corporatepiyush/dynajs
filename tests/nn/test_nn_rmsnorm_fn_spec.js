// covers: contract dyna:nn.rmsnorm
import { rmsnorm } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-rmsnorm");

function refRmsnorm(x, gamma, rows, cols, eps = 1e-5) {
    const out = new Float32Array(rows * cols);
    for (let r = 0; r < rows; r++) {
        let s = 0;
        for (let c = 0; c < cols; c++) {
            const v = x[r * cols + c];
            s += v * v;
        }
        const inv = 1 / Math.sqrt(s / cols + eps);
        for (let c = 0; c < cols; c++) {
            out[r * cols + c] = x[r * cols + c] * inv * gamma[c];
        }
    }
    return out;
}

m.fn("rmsnorm", (t) => {
    t.it("matches reference across aligned/tail shapes and supports in-place", (a) => {
        for (const [rows, cols] of [[0, 4], [2, 0], [1, 1], [3, 7], [4, 16], [5, 33]]) {
            const x = new Float32Array(rows * cols);
            const g = new Float32Array(cols);
            for (let i = 0; i < x.length; i++) x[i] = ((i * 17) % 13) - 6;
            for (let i = 0; i < cols; i++) g[i] = 0.5 + (i % 5) * 0.25;
            const out = new Float32Array(rows * cols);
            a.expect(rmsnorm(out, x, g, rows, cols, 1e-5)).toBe(out);
            if (rows > 0 && cols > 0) {
                a.expect(out).toBeAllClose(refRmsnorm(x, g, rows, cols, 1e-5), 1e-4, 1e-4);
                const inp = Float32Array.from(x);
                rmsnorm(inp, inp, g, rows, cols, 1e-5);
                a.expect(inp).toBeAllClose(out, 1e-6, 1e-6);
            }
        }
    });

    t.it("supports non-zero byteOffset subarrays and default eps", (a) => {
        const padX = new Float32Array(2 + 8), padO = new Float32Array(3 + 8);
        const x = padX.subarray(2, 10), o = padO.subarray(3, 11);
        for (let i = 0; i < 8; i++) x[i] = i + 1;
        const g = new Float32Array([1, 2, 0.5, 1.5]);
        rmsnorm(o, x, g, 2, 4);
        a.expect(o).toBeAllClose(refRmsnorm(x, g, 2, 4, 1e-5), 1e-4, 1e-4);
    });

    t.it("rejects bad eps (incl. f32 underflow), mismatches, partial overlap, detached, immutable, and SAB", (a) => {
        const x = new Float32Array(8), g = new Float32Array(4), o = new Float32Array(8);
        a.expect(() => rmsnorm(o, x, g, 2, 4, 0)).toThrow(RangeError);
        a.expect(() => rmsnorm(o, x, g, 2, 4, -1e-5)).toThrow(RangeError);
        a.expect(() => rmsnorm(o, x, g, 2, 4, 1e-46)).toThrow(RangeError);
        a.expect(() => rmsnorm(o, x, g, 2, 4, Number.MIN_VALUE)).toThrow(RangeError);
        a.expect(() => rmsnorm(o, x, g, 2, 4, Infinity)).toThrow(RangeError);
        a.expect(() => rmsnorm(o, x, g, 2, 4, NaN)).toThrow(RangeError);
        a.expect(() => rmsnorm(new Float32Array(4), x, g, 2, 4)).toThrow(RangeError);
        a.expect(() => rmsnorm(o, x, new Float32Array(3), 2, 4)).toThrow(RangeError);
        const shared = new Float32Array(12);
        a.expect(() => rmsnorm(shared.subarray(0, 8), shared.subarray(4, 12), g, 2, 4)).toThrow(RangeError);
        a.expect(() => rmsnorm(shared.subarray(0, 8), x, shared.subarray(0, 4), 2, 4)).toThrow(RangeError);
        const det = new Float32Array(8);
        det.buffer.transfer();
        a.expect(() => rmsnorm(det, x, g, 2, 4)).toThrow(TypeError);
        a.expect(() => rmsnorm(o, det, g, 2, 4)).toThrow(TypeError);
        const imm = new Float32Array(new ArrayBuffer(32).transferToImmutable());
        a.expect(() => rmsnorm(imm, x, g, 2, 4)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(32);
        a.expect(() => rmsnorm(new Float32Array(sab), x, g, 2, 4)).toThrow(TypeError);
        a.expect(() => rmsnorm(o, new Float32Array(sab), g, 2, 4)).toThrow(TypeError);
    });
});

m.run();

// covers: contract dyna:nn.gelu
import { gelu } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-gelu");

function refErf(z) {
    const s = z < 0 ? -1 : 1;
    const x = Math.abs(z);
    const t = 1 / (1 + 0.3275911 * x);
    const y = 1 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * Math.exp(-x * x);
    return s * y;
}

function refGeluErf(x) {
    return 0.5 * x * (1 + refErf(x / Math.SQRT2));
}

function refGeluTanh(x) {
    const k = Math.sqrt(2 / Math.PI);
    return 0.5 * x * (1 + Math.tanh(k * (x + 0.044715 * x * x * x)));
}

m.fn("gelu", (t) => {
    t.it("computes erf and tanh forms, handles -Infinity/-15/NaN, and supports in-place", (a) => {
        const x = new Float32Array([-Infinity, -20, -15.001, -15, -14.999, -2, -1, 0, 1, 2, 10, Infinity, NaN]);
        const oe = new Float32Array(x.length);
        const ot = new Float32Array(x.length);
        a.expect(gelu(oe, x)).toBe(oe);
        a.expect(gelu(ot, x, { tanh: true })).toBe(ot);
        for (const i of [0, 1, 2, 3, 4]) {
            a.expect(oe[i] === 0 && ot[i] === 0).toBe(true);
        }
        a.expect(oe[7]).toBe(0);
        a.expect(ot[7]).toBe(0);
        a.expect(oe[11]).toBe(Infinity);
        a.expect(ot[11]).toBe(Infinity);
        a.expect(Number.isNaN(oe[12]) && Number.isNaN(ot[12])).toBe(true);
        for (const i of [5, 6, 8, 9, 10]) {
            a.expect(Math.abs(oe[i] - refGeluErf(x[i])) < 1e-4).toBe(true);
            a.expect(Math.abs(ot[i] - refGeluTanh(x[i])) < 1e-4).toBe(true);
        }
        const inp = Float32Array.from(x);
        gelu(inp, inp, { tanh: true });
        a.expect(inp.subarray(0, 11)).toBeAllClose(ot.subarray(0, 11), 1e-6, 1e-6);
        a.expect(inp[11]).toBe(Infinity);
        const inpE = Float32Array.from(x);
        gelu(inpE, inpE);
        a.expect(inpE.subarray(0, 11)).toBeAllClose(oe.subarray(0, 11), 1e-6, 1e-6);
        a.expect(inpE[11]).toBe(Infinity);
    });

    t.it("rejects bad options, length mismatch, partial overlap, detached, immutable, and SAB", (a) => {
        const x = new Float32Array(4), o = new Float32Array(4);
        a.expect(() => gelu(o, x, { bogus: 1 })).toThrow(TypeError);
        a.expect(() => gelu(o, x, { tanh: 1 })).toThrow(TypeError);
        a.expect(() => gelu(new Float32Array(3), x)).toThrow(RangeError);
        const s = new Float32Array(6);
        a.expect(() => gelu(s.subarray(0, 4), s.subarray(1, 5))).toThrow(RangeError);
        const det = new Float32Array(4);
        det.buffer.transfer();
        a.expect(() => gelu(det, x)).toThrow(TypeError);
        const imm = new Float32Array(new ArrayBuffer(16).transferToImmutable());
        a.expect(() => gelu(imm, x)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(16);
        a.expect(() => gelu(new Float32Array(sab), x)).toThrow(TypeError);
    });
});

m.run();

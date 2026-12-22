// covers: contract dyna:nn.softmax
import { softmax } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-softmax");

function refSoftmax(x, rows, cols, keep = null) {
    const out = new Float32Array(rows * cols);
    for (let r = 0; r < rows; r++) {
        let mx = -Infinity;
        for (let c = 0; c < cols; c++) {
            const v = keep && !keep[c] ? -Infinity : x[r * cols + c];
            if (v > mx) mx = v;
        }
        if (mx === -Infinity) continue;
        let s = 0;
        for (let c = 0; c < cols; c++) {
            const v = keep && !keep[c] ? -Infinity : x[r * cols + c];
            const e = v === -Infinity ? 0 : Math.exp(v - mx);
            out[r * cols + c] = e;
            s += e;
        }
        for (let c = 0; c < cols; c++) out[r * cols + c] /= s;
    }
    return out;
}

m.fn("softmax", (t) => {
    t.it("matches reference with and without keep mask, handles all-masked tail, and supports in-place", (a) => {
        for (const [rows, cols] of [[1, 1], [2, 5], [3, 17], [0, 4]]) {
            const x = Float32Array.from({ length: rows * cols }, (_, i) => (i % 7) - 3);
            const o = new Float32Array(rows * cols);
            a.expect(softmax(o, x, rows, cols)).toBe(o);
            if (rows > 0 && cols > 0) {
                a.expect(o).toBeAllClose(refSoftmax(x, rows, cols), 1e-5, 1e-5);
                const keep = new Uint8Array(cols);
                for (let c = 0; c < cols; c++) keep[c] = c % 2 === 0 ? 1 : 0;
                const om = new Float32Array(rows * cols);
                softmax(om, x, rows, cols, keep);
                a.expect(om).toBeAllClose(refSoftmax(x, rows, cols, keep), 1e-5, 1e-5);
                const inp = Float32Array.from(x);
                softmax(inp, inp, rows, cols, keep);
                a.expect(inp).toBeAllClose(om, 1e-6, 1e-6);
            }
        }
        for (const cols of [4, 5, 8, 16, 17]) {
            const allMasked = new Float32Array(cols).fill(3);
            const outZero = new Float32Array(cols).fill(99);
            softmax(outZero, allMasked, 1, cols, new Uint8Array(cols));
            a.expect(outZero.every((v) => v === 0)).toBe(true);
        }
        const padX = new Float32Array(1 + 4), padO = new Float32Array(2 + 4);
        padX.subarray(1, 5).set([0, 1, 2, 3]);
        softmax(padO.subarray(2, 6), padX.subarray(1, 5), 1, 4);
        a.expect(padO.subarray(2, 6)).toBeAllClose(refSoftmax(padX.subarray(1, 5), 1, 4), 1e-5, 1e-5);
    });

    t.it("rejects mismatched lengths, bad mask, partial overlap, detached, immutable, and SAB", (a) => {
        const x = new Float32Array(6), o = new Float32Array(6);
        a.expect(() => softmax(o, x, 2, 3, new Uint8Array(2))).toThrow(RangeError);
        a.expect(() => softmax(o, x, 2, 3, new Int8Array(3))).toThrow(TypeError);
        const det = new Float32Array(6);
        det.buffer.transfer();
        a.expect(() => softmax(det, x, 2, 3)).toThrow(TypeError);
        const imm = new Float32Array(new ArrayBuffer(24).transferToImmutable());
        a.expect(() => softmax(imm, x, 2, 3)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(24);
        a.expect(() => softmax(new Float32Array(sab), x, 2, 3)).toThrow(TypeError);
        const s = new Float32Array(10);
        a.expect(() => softmax(s.subarray(0, 6), s.subarray(2, 8), 2, 3)).toThrow(RangeError);
        const ob = new Uint8Array(24);
        const of = new Float32Array(ob.buffer);
        a.expect(() => softmax(of, x, 2, 3, ob.subarray(0, 3))).toThrow(RangeError);
    });
});

m.run();

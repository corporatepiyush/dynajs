// covers: contract dyna:nn.lstmStep
import { lstmStep } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-lstm-step");
const sig = (x) => 1 / (1 + Math.exp(-x));

function refLstm(x, hp, cp, wih, whh, bih, bhh, I, H) {
    const g = new Float64Array(4 * H), ho = new Float32Array(H), co = new Float32Array(H);
    for (let i = 0; i < 4 * H; i++) {
        let s = (bih ? bih[i] : 0) + (bhh ? bhh[i] : 0);
        for (let k = 0; k < I; k++) s += wih[i * I + k] * x[k];
        for (let k = 0; k < H; k++) s += whh[i * H + k] * hp[k];
        g[i] = s;
    }
    for (let j = 0; j < H; j++) {
        const ig = sig(g[j]), fg = sig(g[H + j]), gg = Math.tanh(g[2 * H + j]), og = sig(g[3 * H + j]);
        co[j] = fg * cp[j] + ig * gg;
        ho[j] = og * Math.tanh(co[j]);
    }
    return { ho, co };
}

m.fn("lstmStep", (t) => {
    t.it("matches PyTorch [i,f,g,o] LSTM formula and supports in-place h/c update", (a) => {
        const I = 3, H = 4;
        const x = Float32Array.from({ length: I }, (_, i) => i * 0.5 - 0.4);
        const hp = Float32Array.from({ length: H }, (_, i) => i * 0.1 - 0.1);
        const cp = Float32Array.from({ length: H }, (_, i) => i * 0.3 - 0.5);
        const wih = Float32Array.from({ length: 4 * H * I }, (_, i) => Math.sin(i * 0.27) * 0.5);
        const whh = Float32Array.from({ length: 4 * H * H }, (_, i) => Math.cos(i * 0.19) * 0.4);
        const bih = Float32Array.from({ length: 4 * H }, (_, i) => (i % 7) * 0.05);
        const bhh = Float32Array.from({ length: 4 * H }, (_, i) => -0.05 * (i % 4));
        const ho = new Float32Array(H), co = new Float32Array(H);
        const ref = refLstm(x, hp, cp, wih, whh, bih, bhh, I, H);
        a.expect(lstmStep(ho, co, x, hp, cp, wih, whh, bih, bhh, I, H)).toBe(ho);
        a.expect(ho).toBeAllClose(ref.ho, 1e-5, 1e-5);
        a.expect(co).toBeAllClose(ref.co, 1e-5, 1e-5);

        const h2 = Float32Array.from(hp), c2 = Float32Array.from(cp);
        const ref2 = refLstm(x, hp, cp, wih, whh, null, null, I, H);
        lstmStep(h2, c2, x, h2, c2, wih, whh, null, null, I, H);
        a.expect(h2).toBeAllClose(ref2.ho, 1e-5, 1e-5);
        a.expect(c2).toBeAllClose(ref2.co, 1e-5, 1e-5);

        /* Heap-scratch path (8 * H > 512 -> H >= 65) + extreme sigmoid stability + partial bias */
        for (const Hb of [64, 65]) {
            const x2 = new Float32Array([0.2, -0.3]);
            const hp2 = Float32Array.from({ length: Hb }, (_, i) => Math.sin(i * 0.1) * 0.3);
            const cp2 = Float32Array.from({ length: Hb }, (_, i) => Math.cos(i * 0.1) * 0.3);
            const wih2 = Float32Array.from({ length: 4 * Hb * 2 }, (_, i) => Math.sin(i * 0.09) * 0.1);
            const whh2 = new Float32Array(4 * Hb * Hb);
            const bih2 = new Float32Array(4 * Hb);
            bih2[0] = 1000; bih2[Hb] = -1000;
            const ho2 = new Float32Array(Hb), co2 = new Float32Array(Hb);
            const r = refLstm(x2, hp2, cp2, wih2, whh2, bih2, null, 2, Hb);
            lstmStep(ho2, co2, x2, hp2, cp2, wih2, whh2, bih2, null, 2, Hb);
            a.expect(ho2).toBeAllClose(r.ho, 1e-4, 1e-4);
            a.expect(co2).toBeAllClose(r.co, 1e-4, 1e-4);
        }
    });

    t.it("rejects hOut/cOut overlap, mismatches, detached, immutable, and SAB", (a) => {
        const x = new Float32Array(2), hp = new Float32Array(3), cp = new Float32Array(3);
        const ho = new Float32Array(3), co = new Float32Array(3);
        const wih = new Float32Array(24), whh = new Float32Array(36);
        a.expect(() => lstmStep(ho, ho, x, hp, cp, wih, whh, null, null, 2, 3)).toThrow(RangeError);
        a.expect(() => lstmStep(ho, co, x, hp, cp, wih, whh, new Float32Array(1), null, 2, 3)).toThrow(RangeError);
        const det = new Float32Array(3); det.buffer.transfer();
        a.expect(() => lstmStep(det, co, x, hp, cp, wih, whh, null, null, 2, 3)).toThrow(TypeError);
        const imm = new Float32Array(new ArrayBuffer(12).transferToImmutable());
        a.expect(() => lstmStep(ho, imm, x, hp, cp, wih, whh, null, null, 2, 3)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(12);
        a.expect(() => lstmStep(new Float32Array(sab), co, x, hp, cp, wih, whh, null, null, 2, 3)).toThrow(TypeError);
    });
});

m.run();

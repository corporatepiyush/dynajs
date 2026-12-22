// covers: contract dyna:nn.gruStep
import { gruStep } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-gru-step");
const sig = (x) => 1 / (1 + Math.exp(-x));

function refGru(x, hp, wih, whh, bih, bhh, I, H) {
    const gi = new Float64Array(3 * H), gh = new Float64Array(3 * H), out = new Float32Array(H);
    for (let i = 0; i < 3 * H; i++) {
        let s = bih ? bih[i] : 0;
        for (let k = 0; k < I; k++) s += wih[i * I + k] * x[k];
        gi[i] = s;
        let t = bhh ? bhh[i] : 0;
        for (let k = 0; k < H; k++) t += whh[i * H + k] * hp[k];
        gh[i] = t;
    }
    for (let j = 0; j < H; j++) {
        const r = sig(gi[j] + gh[j]);
        const z = sig(gi[H + j] + gh[H + j]);
        const n = Math.tanh(gi[2 * H + j] + r * gh[2 * H + j]);
        out[j] = (1 - z) * n + z * hp[j];
    }
    return out;
}

m.fn("gruStep", (t) => {
    t.it("matches PyTorch [r,z,n] GRU formula with and without bias and in-place hOut===hPrev", (a) => {
        const I = 3, H = 4;
        const x = Float32Array.from({ length: I }, (_, i) => i * 0.4 - 0.3);
        const hp = Float32Array.from({ length: H }, (_, i) => i * 0.2 - 0.3);
        const wih = Float32Array.from({ length: 3 * H * I }, (_, i) => Math.sin(i * 0.3) * 0.5);
        const whh = Float32Array.from({ length: 3 * H * H }, (_, i) => Math.cos(i * 0.2) * 0.4);
        const bih = Float32Array.from({ length: 3 * H }, (_, i) => (i % 5) * 0.1 - 0.2);
        const bhh = Float32Array.from({ length: 3 * H }, (_, i) => (i % 3) * 0.1 - 0.1);
        const ho = new Float32Array(H);
        a.expect(gruStep(ho, x, hp, wih, whh, bih, bhh, I, H)).toBe(ho);
        a.expect(ho).toBeAllClose(refGru(x, hp, wih, whh, bih, bhh, I, H), 1e-5, 1e-5);
        const hInplace = Float32Array.from(hp);
        gruStep(hInplace, x, hInplace, wih, whh, null, null, I, H);
        a.expect(hInplace).toBeAllClose(refGru(x, hp, wih, whh, null, null, I, H), 1e-5, 1e-5);
        gruStep(ho, x, hp, wih, whh, bih, null, I, H);
        a.expect(ho).toBeAllClose(refGru(x, hp, wih, whh, bih, null, I, H), 1e-5, 1e-5);
        gruStep(ho, x, hp, wih, whh, null, bhh, I, H);
        a.expect(ho).toBeAllClose(refGru(x, hp, wih, whh, null, bhh, I, H), 1e-5, 1e-5);

        /* Heap-scratch path (6 * H > 512 -> H >= 86) + extreme sigmoid stability */
        for (const Hb of [85, 86]) {
            const x2 = new Float32Array([0.3, -0.4]);
            const hp2 = Float32Array.from({ length: Hb }, (_, i) => Math.sin(i * 0.1) * 0.5);
            const wih2 = Float32Array.from({ length: 3 * Hb * 2 }, (_, i) => Math.sin(i * 0.07) * 0.1);
            const whh2 = new Float32Array(3 * Hb * Hb);
            const bih2 = new Float32Array(3 * Hb);
            bih2[0] = 1000; bih2[Hb] = -1000;
            const ho2 = new Float32Array(Hb);
            gruStep(ho2, x2, hp2, wih2, whh2, bih2, null, 2, Hb);
            a.expect(ho2).toBeAllClose(refGru(x2, hp2, wih2, whh2, bih2, null, 2, Hb), 1e-4, 1e-4);
        }
    });

    t.it("rejects mismatches, illegal overlap, detached, immutable, and SAB", (a) => {
        const x = new Float32Array(2), hp = new Float32Array(3), ho = new Float32Array(3);
        const wih = new Float32Array(18), whh = new Float32Array(27);
        a.expect(() => gruStep(ho, x, hp, wih, whh, new Float32Array(2), null, 2, 3)).toThrow(RangeError);
        a.expect(() => gruStep(whh.subarray(0, 3), x, hp, wih, whh, null, null, 2, 3)).toThrow(RangeError);
        const det = new Float32Array(3); det.buffer.transfer();
        a.expect(() => gruStep(det, x, hp, wih, whh, null, null, 2, 3)).toThrow(TypeError);
        const imm = new Float32Array(new ArrayBuffer(12).transferToImmutable());
        a.expect(() => gruStep(imm, x, hp, wih, whh, null, null, 2, 3)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(12);
        a.expect(() => gruStep(new Float32Array(sab), x, hp, wih, whh, null, null, 2, 3)).toThrow(TypeError);
    });
});

m.run();

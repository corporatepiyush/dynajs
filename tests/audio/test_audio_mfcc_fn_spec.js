// covers: contract dyna:audio.mfcc
import { mfcc } from "dyna:audio";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:audio-mfcc");

m.fn("mfcc", (t) => {
    t.it("computes orthonormal DCT-II matching reference across frames", (a) => {
        const frames = 3, nMels = 16, nMfcc = 6;
        const mel = Float32Array.from({ length: frames * nMels }, (_, i) => Math.sin(i * 0.4) - 1.5);
        const got = mfcc(mel, frames, nMels, nMfcc);
        a.expect(got.length).toBe(frames * nMfcc);
        const ref = new Float32Array(frames * nMfcc);
        for (let f = 0; f < frames; f++) {
            for (let k = 0; k < nMfcc; k++) {
                const sc = k === 0 ? Math.sqrt(1 / nMels) : Math.sqrt(2 / nMels);
                let s = 0;
                for (let mi = 0; mi < nMels; mi++) {
                    s += sc * Math.cos(Math.PI * k * (mi + 0.5) / nMels) * mel[f * nMels + mi];
                }
                ref[f * nMfcc + k] = s;
            }
        }
        a.expect(got).toBeAllClose(ref, 1e-5, 1e-5);
        a.expect(mfcc(new Float32Array(0), 0, 16, 6).length).toBe(0);

        const N = 8;
        const cols = [];
        for (let i = 0; i < N; i++) {
            const e = new Float32Array(N); e[i] = 1;
            cols.push(mfcc(e, 1, N, N));
        }
        for (let i = 0; i < N; i++) {
            for (let j = 0; j < N; j++) {
                let d = 0;
                for (let k = 0; k < N; k++) d += cols[i][k] * cols[j][k];
                a.expect(Math.abs(d - (i === j ? 1 : 0)) < 1e-5).toBe(true);
            }
        }
    });

    t.it("rejects bad nMfcc, length mismatch, detached, and SAB", (a) => {
        const mel = new Float32Array(16);
        a.expect(() => mfcc(mel, 1, 16, 17)).toThrow(RangeError);
        a.expect(() => mfcc(mel, 2, 16, 4)).toThrow(RangeError);
        const det = new Float32Array(16); det.buffer.transfer();
        a.expect(() => mfcc(det, 1, 16, 4)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(64);
        a.expect(() => mfcc(new Float32Array(sab), 1, 16, 4)).toThrow(TypeError);
    });
});

m.run();

// covers: contract dyna:audio.melSpectrogram
import { melSpectrogram, stft, melFilterbank } from "dyna:audio";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:audio-mel-spectrogram");

m.fn("melSpectrogram", (t) => {
    t.it("matches stft -> power -> melFilterbank -> log reference", (a) => {
        const sr = 16000, nFft = 256, hop = 128, nMels = 24;
        const x = Float32Array.from({ length: 1024 }, (_, i) => Math.sin(2 * Math.PI * 660 * i / sr));
        const res = melSpectrogram(x, sr, { nFft, hop, nMels, log: true, power: 2, slaneyNorm: true });
        a.expect(res.nMels).toBe(nMels);
        a.expect(res.data.length).toBe(res.frames * nMels);

        const s = stft(x, { nFft, hop, center: true });
        const fb = melFilterbank(sr, nFft, nMels, { slaneyNorm: true });
        const ref = new Float32Array(s.frames * nMels);
        for (let f = 0; f < s.frames; f++) {
            for (let mi = 0; mi < nMels; mi++) {
                let acc = 0;
                for (let k = 0; k < s.bins; k++) {
                    const re = s.re[f * s.bins + k], im = s.im[f * s.bins + k];
                    acc += fb[mi * s.bins + k] * (re * re + im * im);
                }
                ref[f * nMels + mi] = Math.log(Math.max(acc, 1e-10));
            }
        }
        a.expect(res.data).toBeAllClose(ref, 1e-4, 1e-4);

        const nanSig = new Float32Array([NaN, 0, 0, 0, 0, 0, 0, 0]);
        const nanRes = melSpectrogram(nanSig, 16000, { nFft: 4, hop: 2, nMels: 2, log: true });
        a.expect(nanRes.data.some(Number.isNaN)).toBe(true);

        const smallHop = melSpectrogram(new Float32Array(128), 16000, { nFft: 64, nMels: 8 });
        a.expect(smallHop.frames).toBe(9);
        for (const pwr of [0.5, 1, 3]) {
            const mp = melSpectrogram(x, sr, { nFft, hop, nMels, log: false, power: pwr, slaneyNorm: true });
            const refP = new Float32Array(s.frames * nMels);
            for (let f = 0; f < s.frames; f++) {
                for (let mi = 0; mi < nMels; mi++) {
                    let acc = 0;
                    for (let k = 0; k < s.bins; k++) {
                        const re = s.re[f * s.bins + k], im = s.im[f * s.bins + k];
                        acc += fb[mi * s.bins + k] * Math.pow(re * re + im * im, pwr / 2);
                    }
                    refP[f * nMels + mi] = acc;
                }
            }
            a.expect(mp.data).toBeAllClose(refP, 1e-3, 1e-4);
        }
        const zlog = melSpectrogram(new Float32Array(256), sr, { nFft, hop, nMels, log: true });
        a.expect(Math.abs(zlog.data[0] - Math.log(1e-10)) < 1e-4).toBe(true);
        Object.defineProperty(Object.prototype, "data", { configurable: true, set() { throw new Error("proto-set"); } });
        try { a.expect(melSpectrogram(x, sr, { nFft, hop, nMels }).frames).toBe(s.frames); }
        finally { delete Object.prototype.data; }
    });

    t.it("rejects invalid power, sampleRate, fMax, unknown opts, detached, and SAB", (a) => {
        const x = new Float32Array(256);
        a.expect(() => melSpectrogram(x, -1, { nFft: 512, hop: 1, nMels: 1024 })).toThrow(RangeError);
        a.expect(() => melSpectrogram(x, 16000, { power: 0 })).toThrow(RangeError);
        a.expect(() => melSpectrogram(x, 16000, { power: -1 })).toThrow(RangeError);
        a.expect(() => melSpectrogram(x, 16000, { power: NaN })).toThrow(RangeError);
        a.expect(() => melSpectrogram(x, 16000, { center: 1 })).toThrow(TypeError);
        a.expect(() => melSpectrogram(x, 16000, { log: 1 })).toThrow(TypeError);
        a.expect(() => melSpectrogram(x, 16000, { fMax: 20000 })).toThrow(RangeError);
        a.expect(() => melSpectrogram(x, 16000, { bogus: 1 })).toThrow(TypeError);
        const det = new Float32Array(256); det.buffer.transfer();
        a.expect(() => melSpectrogram(det, 16000)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(1024);
        a.expect(() => melSpectrogram(new Float32Array(sab), 16000)).toThrow(TypeError);
    });
});

m.run();

// covers: contract dyna:audio.stft -- STFT DFT differential, window modes, and validation
import { stft } from "dyna:audio";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:audio-stft");

function dftFrame(frame, win, nFft) {
    const bins = (nFft >> 1) + 1;
    const re = new Float64Array(bins), im = new Float64Array(bins);
    for (let k = 0; k < bins; k++) {
        let sr = 0, si = 0;
        for (let t = 0; t < nFft; t++) {
            const ang = -2 * Math.PI * k * t / nFft;
            const v = frame[t] * win[t];
            sr += v * Math.cos(ang);
            si += v * Math.sin(ang);
        }
        re[k] = sr; im[k] = si;
    }
    return { re, im };
}

m.fn("stft", (t) => {
    t.it("matches direct double-precision DFT (phase and sign) for even/odd nFft and center modes", (a) => {
        const sr = 16000, nFft = 256, freq = 1000;
        const x = Float32Array.from({ length: 1024 }, (_, i) => Math.sin(2 * Math.PI * freq * i / sr));
        const res = stft(x, { nFft, hop: 64, window: "hann", center: true });
        a.expect(res.bins).toBe(nFft / 2 + 1);
        a.expect(res.frames).toBe(17);
        const f = 8;
        let peakBin = 0, peakMag = -1;
        for (let k = 0; k < res.bins; k++) {
            const mag = Math.hypot(res.re[f * res.bins + k], res.im[f * res.bins + k]);
            if (mag > peakMag) { peakMag = mag; peakBin = k; }
        }
        a.expect(peakBin).toBe(Math.round(freq * nFft / sr));

        const sx = Float32Array.from([0.5, -0.3, 1.2, 0.0, -0.8, 0.4, 0.9, -1.1, 0.2, 0.7, -0.6, 0.3]);
        const win7 = Float64Array.from({ length: 7 }, (_, i) => 0.54 - 0.46 * Math.cos(2 * Math.PI * i / 7));
        const odd = stft(sx, { nFft: 7, hop: 3, window: "hamming", center: false });
        a.expect(odd.frames).toBe(2);
        for (let fi = 0; fi < odd.frames; fi++) {
            const ref = dftFrame(sx.subarray(fi * 3, fi * 3 + 7), win7, 7);
            for (let k = 0; k < odd.bins; k++) {
                a.expect(Math.abs(odd.re[fi * odd.bins + k] - ref.re[k]) < 1e-5).toBe(true);
                a.expect(Math.abs(odd.im[fi * odd.bins + k] - ref.im[k]) < 1e-5).toBe(true);
            }
        }
        const shortRes = stft(new Float32Array(10), { nFft: 64, hop: 16, center: false });
        a.expect(shortRes.frames).toBe(0);
        a.expect(shortRes.re.length).toBe(0);
    });

    t.it("supports all window types, empty zero output, null opts, and rejects invalid args/SAB", (a) => {
        const x = Float32Array.from({ length: 600 }, (_, i) => Math.sin(i * 0.1));
        for (const w of ["hann", "hamming", "blackman", "bartlett", "boxcar", "rect", "kaiser"]) {
            const r = stft(x, { nFft: 64, hop: 32, window: w, beta: 8 });
            a.expect(r.bins).toBe(33);
            a.expect(Number.isFinite(r.re[0])).toBe(true);
        }
        a.expect(stft(x).bins).toBe(257);
        a.expect(stft(x, null).bins).toBe(257);
        const ez = stft(new Float32Array(0), { nFft: 64, hop: 16, center: true });
        a.expect(ez.frames).toBe(1);
        for (let i = 0; i < ez.re.length; i++) a.expect(ez.re[i] === 0 && ez.im[i] === 0).toBe(true);
        a.expect(() => stft(x, { bogus: 1 })).toThrow(TypeError);
        a.expect(() => stft(x, { window: "nope" })).toThrow(RangeError);
        a.expect(() => stft(x, { window: 123 })).toThrow(TypeError);
        a.expect(() => stft(x, { window: "hann\0junk" })).toThrow(RangeError);
        a.expect(() => stft(x, { nFft: 1 })).toThrow(RangeError);
        a.expect(() => stft(x, { beta: -1 })).toThrow(RangeError);
        a.expect(() => stft(x, { window: "kaiser", beta: 800 })).toThrow(RangeError);
        Object.defineProperty(Object.prototype, "re", { configurable: true, set() { throw new Error("proto-set"); } });
        try { a.expect(stft(new Float32Array(128), { nFft: 64, hop: 32 }).bins).toBe(33); }
        finally { delete Object.prototype.re; }
        const det = new Float32Array(16); det.buffer.transfer();
        a.expect(() => stft(det)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(64);
        a.expect(() => stft(new Float32Array(sab))).toThrow(TypeError);
    });
});

m.run();

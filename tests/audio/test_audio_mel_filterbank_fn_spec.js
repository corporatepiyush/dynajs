// covers: contract dyna:audio.melFilterbank -- HTK Mel filterbank differential and validation
import { melFilterbank } from "dyna:audio";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:audio-mel-filterbank");

function hzToMel(hz) { return 2595 * Math.log10(1 + hz / 700); }
function melToHz(mel) { return 700 * (Math.pow(10, mel / 2595) - 1); }

m.fn("melFilterbank", (t) => {
    t.it("matches exact HTK triangular formula (unnormalized and slaneyNorm) with fMin > 0", (a) => {
        const sr = 16000, nFft = 512, nMels = 40, bins = 257;
        for (const [fMin, fMax, slaney] of [[0, 8000, false], [100, 7500, true]]) {
            const fb = melFilterbank(sr, nFft, nMels, { fMin, fMax, slaneyNorm: slaney });
            a.expect(fb.length).toBe(nMels * bins);
            const m0 = hzToMel(fMin), m1 = hzToMel(fMax);
            const hz = Float64Array.from({ length: nMels + 2 }, (_, i) => melToHz(m0 + (m1 - m0) * i / (nMels + 1)));
            for (let mi = 0; mi < nMels; mi++) {
                const lo = hz[mi], mid = hz[mi + 1], hi = hz[mi + 2];
                const scale = slaney ? 2.0 / (hi - lo) : 1.0;
                for (let k = 0; k < bins; k++) {
                    const fk = k * sr / nFft;
                    let w = 0;
                    if (fk >= lo && fk <= mid && mid > lo) w = (fk - lo) / (mid - lo);
                    else if (fk > mid && fk <= hi && hi > mid) w = (hi - fk) / (hi - mid);
                    w *= scale;
                    a.expect(Math.abs(fb[mi * bins + k] - w) < 1e-5).toBe(true);
                }
            }
        }
        a.expect(melFilterbank(sr, nFft, nMels, null).length).toBe(nMels * bins);
    });

    t.it("rejects bad frequencies, tiny-sr Nyquist violations, counts, and unknown options", (a) => {
        a.expect(() => melFilterbank(16000, 512, 0)).toThrow(RangeError);
        a.expect(() => melFilterbank(16000, 512, 1025)).toThrow(RangeError);
        a.expect(() => melFilterbank(16000, 1, 10)).toThrow(RangeError);
        a.expect(() => melFilterbank(16000, 65537, 10)).toThrow(RangeError);
        a.expect(() => melFilterbank(0, 512, 10)).toThrow(RangeError);
        a.expect(() => melFilterbank(-1, 65536, 1024)).toThrow(RangeError);
        a.expect(() => melFilterbank(1e-10, 4, 2, { fMax: 5e-10 })).toThrow(RangeError);
        a.expect(() => melFilterbank(16000, 512, 40, { fMin: 4000, fMax: 4000 })).toThrow(RangeError);
        a.expect(() => melFilterbank(16000, 512, 40, { fMin: 4000, fMax: 2000 })).toThrow(RangeError);
        a.expect(() => melFilterbank(16000, 512, 40, { fMin: -1 })).toThrow(RangeError);
        a.expect(() => melFilterbank(16000, 512, 40, { fMax: 9000 })).toThrow(RangeError);
        a.expect(() => melFilterbank(16000, 512, 40, { slaneyNorm: 1 })).toThrow(TypeError);
        a.expect(() => melFilterbank(16000, 512, 40, { bogus: 1 })).toThrow(TypeError);
    });
});

m.run();

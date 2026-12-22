// covers: contract dyna:audio.spectralDescriptors -- centroid, bandwidth, rolloff, flatness, flux, crest, silence, NaN, validation
import { spectralDescriptors } from "dyna:audio";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:audio-spectral-desc");

m.fn("spectralDescriptors", (t) => {
    t.it("computes exact centroid, bandwidth, rolloff, scale-invariant flatness, flux, and crest", (a) => {
        const mag = new Float32Array([
            0, 0, 10, 0, 0,
            0, 0, 0, 0, 0,
            1, 1, 1, 1, 1,
        ]);
        const r = spectralDescriptors(mag, 3, 8, 8000, { rolloff: 0.85 });
        a.expect(Math.abs(r.centroid[0] - 2000) < 1e-3).toBe(true);
        a.expect(Math.abs(r.bandwidth[0]) < 1e-3).toBe(true);
        a.expect(Math.abs(r.rolloff[0] - 2000) < 1e-3).toBe(true);
        a.expect(Math.abs(r.flux[0]) < 1e-6).toBe(true);
        a.expect(Math.abs(r.crest[0] - Math.sqrt(5)) < 1e-4).toBe(true);
        a.expect(r.centroid[1]).toBe(0);
        a.expect(r.flatness[1]).toBe(0);
        a.expect(r.flux[1]).toBe(0);
        a.expect(Math.abs(r.flatness[2] - 1) < 1e-5).toBe(true);
        a.expect(Math.abs(r.crest[2] - 1) < 1e-5).toBe(true);
        a.expect(Math.abs(r.flux[2] - Math.sqrt(5)) < 1e-4).toBe(true);

        // Scale-invariant flatness <= 1 on tiny bins
        const tiny = spectralDescriptors(new Float32Array([0, 0, 0, 0, 5e-10]), 1, 8, 8000);
        a.expect(tiny.flatness[0] >= 0 && tiny.flatness[0] <= 1 && tiny.flatness[0] < 1e-4).toBe(true);
        const tinyTone = spectralDescriptors(new Float32Array([0, 0, 1e-12, 0, 0]), 1, 8, 8000);
        a.expect(tinyTone.flatness[0] >= 0 && tinyTone.flatness[0] <= 1 && tinyTone.flatness[0] < 1e-4).toBe(true);

        // Subnormal rolloff skips zero DC bins
        const sub = spectralDescriptors(new Float32Array([0, 0, 1e-45, 0, 0]), 1, 8, 8000, { rolloff: 1e-300 });
        a.expect(Math.abs(sub.rolloff[0] - 2000) < 1e-3).toBe(true);

        // Huge finite mag & sampleRate stay finite
        const big = spectralDescriptors(new Float32Array([0, 1e30, 1e30, 1e30, 1e30]), 1, 8, 1e30);
        a.expect(Number.isFinite(big.centroid[0]) && Number.isFinite(big.bandwidth[0])).toBe(true);

        // Odd nFft & empty frames & null opts
        const odd = spectralDescriptors(new Float32Array([0, 1, 0]), 1, 5, 5000, null);
        a.expect(Math.abs(odd.centroid[0] - 1000) < 1e-2).toBe(true);
        const empty = spectralDescriptors(new Float32Array(0), 0, 8, 8000);
        a.expect(empty.centroid.length).toBe(0);
    });

    t.it("marks negative/non-finite frames NaN (recovering on next clean frame) and rejects bad args", (a) => {
        const bad = new Float32Array([1, -1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1]);
        const r = spectralDescriptors(bad, 3, 8, 8000);
        a.expect(Number.isNaN(r.centroid[0])).toBe(true);
        a.expect(Number.isNaN(r.flux[0])).toBe(true);
        a.expect(Number.isNaN(r.flux[1])).toBe(true);
        a.expect(Number.isNaN(r.centroid[1])).toBe(false);
        a.expect(Number.isNaN(r.flux[2])).toBe(false);
        a.expect(Number.isNaN(spectralDescriptors(new Float32Array([1, NaN, 1, 1, 1]), 1, 8, 8000).centroid[0])).toBe(true);
        a.expect(Number.isNaN(spectralDescriptors(new Float32Array([1, Infinity, 1, 1, 1]), 1, 8, 8000).centroid[0])).toBe(true);

        const ok = new Float32Array(5);
        a.expect(() => spectralDescriptors()).toThrow(/expected/i);
        a.expect(() => spectralDescriptors(ok, 1, 8, 0)).toThrow(/sampleRate/i);
        a.expect(() => spectralDescriptors(ok, 1, 8, 1e280)).toThrow(/sampleRate/i);
        a.expect(() => spectralDescriptors(new Float32Array(2), 1, 2, 5e-324)).toThrow(/sampleRate/i);
        a.expect(() => spectralDescriptors(ok, 1, 8, 8000, { rolloff: 1 })).toThrow(/rolloff/i);
        a.expect(() => spectralDescriptors(ok, 1, 8, 8000, { rolloff: 0 })).toThrow(/rolloff/i);
        a.expect(() => spectralDescriptors(ok, 1, 8, 8000, { rolloff: NaN })).toThrow(/rolloff/i);
        a.expect(() => spectralDescriptors(ok, 1, 8, 8000, { bogus: 1 })).toThrow(/unknown option/i);
        a.expect(() => spectralDescriptors(new Float32Array(4), 1, 8, 8000)).toThrow(/length/i);
        a.expect(() => spectralDescriptors(new Float32Array(4), 0, 8, 8000)).toThrow(/length/i);
        const hm = new Float32Array(5);
        a.expect(() => spectralDescriptors(hm, 1, 8, 8000, {
            get rolloff() { hm.buffer.transfer(); return 0.5; },
        })).toThrow(/detached/i);
        a.expect(() => spectralDescriptors(new Float32Array(new SharedArrayBuffer(20)), 1, 8, 8000)).toThrow(TypeError);
        a.expect(() => spectralDescriptors(new Int32Array(5), 1, 8, 8000)).toThrow(TypeError);
        // Invalid sampleRate throws before running hostile opts getter
        let ran = false;
        a.expect(() => spectralDescriptors(ok, 1, 8, 0, { get rolloff() { ran = true; return 0.5; } })).toThrow(/sampleRate/i);
        a.expect(ran).toBe(false);
    });
});

m.run();

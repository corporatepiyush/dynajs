// covers: contract dyna:audio.yinPitch -- 440Hz/220Hz sine tracking, center default, noise/DC/silence, NaN/Inf, clamp, validation
import { yinPitch } from "dyna:audio";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:audio-yin-pitch");

m.fn("yinPitch", (t) => {
    t.it("tracks 440 Hz and 220 Hz sine waves and handles center, noise, DC, silence, and NaN/Inf", (a) => {
        const sr = 16000;
        const n = 4096;
        for (const freq of [440, 220]) {
            const sig = new Float32Array(n);
            for (let i = 0; i < n; i++) sig[i] = Math.sin(2 * Math.PI * freq * i / sr);
            const r = yinPitch(sig, sr, { frameLen: 1024, hop: 256, center: false });
            a.expect(r.frames).toBe(r.f0.length);
            a.expect(r.f0.length).toBe(r.aperiodicity.length);
            for (let i = 0; i < r.frames; i++) {
                a.expect(Math.abs(r.f0[i] - freq) < 1.5).toBe(true);
                a.expect(r.aperiodicity[i] < 0.05).toBe(true);
            }
            const rc = yinPitch(sig, sr, null);
            a.expect(rc.frames).toBeGreaterThan(r.frames);
            a.expect(Math.abs(rc.f0[Math.floor(rc.frames / 2)] - freq) < 1.5).toBe(true);
        }

        // White noise is unvoiced
        let seed = 0x9e3779b9;
        const noise = new Float32Array(1024);
        for (let i = 0; i < noise.length; i++) {
            seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
            noise[i] = (seed >>> 8) / 16777216 - 0.5;
        }
        const rn0 = yinPitch(noise, sr, { frameLen: 1024, hop: 256, center: false });
        a.expect(rn0.f0[0]).toBe(0);
        a.expect(rn0.aperiodicity[0] < 1).toBe(true);

        // Constant DC signal has zero difference -> f0 = 0, aperiodicity = 1
        const dc = new Float32Array(1024).fill(1);
        const rd = yinPitch(dc, sr, { frameLen: 1024, hop: 256, center: false });
        a.expect(rd.f0[0]).toBe(0);

        const sil = new Float32Array(1024);
        const rs = yinPitch(sil, sr, { frameLen: 1024, hop: 256, center: false });
        a.expect(rs.f0[0]).toBe(0);
        a.expect(rs.aperiodicity[0]).toBe(1);

        sil[20] = NaN;
        const rn = yinPitch(sil, sr, { frameLen: 1024, hop: 256, center: false });
        a.expect(Number.isNaN(rn.f0[0])).toBe(true);
        a.expect(Number.isNaN(rn.aperiodicity[0])).toBe(true);
        sil[20] = -Infinity;
        a.expect(Number.isNaN(yinPitch(sil, sr, { frameLen: 1024, hop: 256, center: false }).f0[0])).toBe(true);
    });

    t.it("rejects invalid sampleRate, frequency bounds, threshold, frameLen, hostile detach, and SAB", (a) => {
        const x = new Float32Array(1024);
        a.expect(() => yinPitch()).toThrow(/expected/i);
        a.expect(() => yinPitch(x, 0)).toThrow(/sampleRate/i);
        a.expect(() => yinPitch(x, 1e280)).toThrow(/sampleRate/i);
        a.expect(() => yinPitch(x, 100)).toThrow(/fMin/i);
        a.expect(() => yinPitch(x, 16000, { fMin: 500, fMax: 400 })).toThrow(/fMin/i);
        a.expect(() => yinPitch(x, 16000, { fMin: 0 })).toThrow(/fMin/i);
        a.expect(() => yinPitch(x, 16000, { fMax: 9000 })).toThrow(/fMax/i);
        a.expect(() => yinPitch(x, 16000, { threshold: 0 })).toThrow(/threshold/i);
        a.expect(() => yinPitch(x, 16000, { threshold: 1 })).toThrow(/threshold/i);
        a.expect(() => yinPitch(x, 16000, { threshold: NaN })).toThrow(/threshold/i);
        a.expect(() => yinPitch(x, 16000, { frameLen: 15 })).toThrow(RangeError);
        a.expect(() => yinPitch(x, 16000, { hop: 0 })).toThrow(RangeError);
        a.expect(() => yinPitch(x, 48000, { frameLen: 16, fMin: 500, fMax: 1000 })).toThrow(/frameLen/i);
        a.expect(() => yinPitch(x, 16000, { bogus: 1 })).toThrow(/unknown option/i);
        let ran = false;
        a.expect(() => yinPitch(x, 0, { get frameLen() { ran = true; return 1024; } })).toThrow(/sampleRate/i);
        a.expect(ran).toBe(false);
        const hx = new Float32Array(1024);
        a.expect(() => yinPitch(hx, 16000, { get frameLen() { hx.buffer.transfer(); return 1024; } })).toThrow(/detached/i);
        a.expect(() => yinPitch(new Float32Array(new SharedArrayBuffer(64)), 16000)).toThrow(TypeError);
        a.expect(() => yinPitch(new Float64Array(64), 16000)).toThrow(TypeError);
    });
});

m.run();

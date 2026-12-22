// covers: contract dyna:audio.istft -- ISTFT reconstruction, length trimming/padding, and validation
import { stft, istft } from "dyna:audio";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:audio-istft");

m.fn("istft", (t) => {
    t.it("reconstructs accurately across overlaps, omitted/trimmed/padded lengths, and zero frames", (a) => {
        const x = Float32Array.from({ length: 1024 }, (_, i) =>
            0.6 * Math.sin(2 * Math.PI * 440 * i / 16000) + 0.3 * Math.cos(2 * Math.PI * 1200 * i / 16000));
        for (const hop of [64, 128]) {
            const s = stft(x, { nFft: 256, hop, window: "hann", center: true });
            const y = istft(s.re, s.im, s.frames, { nFft: 256, hop, window: "hann", center: true, length: x.length });
            a.expect(y.length).toBe(x.length);
            a.expect(y).toBeAllClose(x, 1e-4, 1e-4);
            const yAuto = istft(s.re, s.im, s.frames, { nFft: 256, hop, window: "hann", center: true });
            a.expect(yAuto.length).toBe(x.length);
            a.expect(yAuto).toBeAllClose(x, 1e-4, 1e-4);
        }
        const s = stft(x.subarray(0, 256), { nFft: 64, hop: 16, center: true });
        a.expect(istft(s.re, s.im, s.frames, { nFft: 64, hop: 16, length: 100 }).length).toBe(100);
        const padded = istft(s.re, s.im, s.frames, { nFft: 64, hop: 16, length: 300 });
        a.expect(padded.length).toBe(300);
        a.expect(padded[299]).toBe(0);
        const z = istft(new Float32Array(0), new Float32Array(0), 0, { nFft: 64, hop: 16, length: 10 });
        a.expect(Array.from(z)).toEqual([0, 0, 0, 0, 0, 0, 0, 0, 0, 0]);
        a.expect(istft(new Float32Array(0), new Float32Array(0), 0, { nFft: 64, hop: 16 }).length).toBe(0);

        const nocola = istft(new Float32Array([1, 0, 0, 0, 0]), new Float32Array(5), 1,
            { nFft: 8, hop: 8, window: "hann", center: false });
        a.expect(nocola[0]).toBe(0);
    });

    t.it("rejects mismatched buffers, bad opts, detached, and SAB on re and im", (a) => {
        const re = new Float32Array(33), im = new Float32Array(33);
        a.expect(() => istft(re, new Float32Array(10), 1, { nFft: 64 })).toThrow(RangeError);
        a.expect(() => istft(new Float32Array(10), im, 1, { nFft: 64 })).toThrow(RangeError);
        a.expect(() => istft(re, im, -1, { nFft: 64 })).toThrow(RangeError);
        a.expect(() => istft(re, im, 1, { nFft: 1 })).toThrow(RangeError);
        a.expect(() => istft(re, im, 1, { nFft: 64, hop: 0 })).toThrow(RangeError);
        a.expect(() => istft(re, im, 1, { nFft: 64, center: "yes" })).toThrow(TypeError);
        a.expect(() => istft(re, im, 1, { nFft: 64, length: -1 })).toThrow(RangeError);
        a.expect(() => istft(re, im, 1, { nFft: 64, bogus: 1 })).toThrow(TypeError);
        const det = new Float32Array(33); det.buffer.transfer();
        a.expect(() => istft(det, im, 1, { nFft: 64 })).toThrow(TypeError);
        a.expect(() => istft(re, det, 1, { nFft: 64 })).toThrow(TypeError);
        const sab = new SharedArrayBuffer(33 * 4);
        a.expect(() => istft(new Float32Array(sab), im, 1, { nFft: 64 })).toThrow(TypeError);
        a.expect(() => istft(re, new Float32Array(sab), 1, { nFft: 64 })).toThrow(TypeError);
    });
});

m.run();

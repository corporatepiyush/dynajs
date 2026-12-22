// covers: contract dyna:nn.upsample2d -- nearest and bilinear (alignCorners) 2D interpolation
import { upsample2d } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-upsample2d");

m.fn("upsample2d", (t) => {
    t.it("matches PyTorch nearest and bilinear (alignCorners true/false) outputs", (a) => {
        const x = new Float32Array([1, 2, 3, 4]);
        const near = new Float32Array(16);
        a.expect(upsample2d(near, x, 1, 1, 2, 2, 4, 4)).toBe(near);
        a.expect(Array.from(near)).toEqual([
            1, 1, 2, 2,
            1, 1, 2, 2,
            3, 3, 4, 4,
            3, 3, 4, 4,
        ]);

        const ac = new Float32Array(9);
        upsample2d(ac, x, 1, 1, 2, 2, 3, 3, { mode: "bilinear", alignCorners: true });
        a.expect(ac).toBeAllClose(new Float32Array([1, 1.5, 2, 2, 2.5, 3, 3, 3.5, 4]), 1e-5, 1e-5);

        const hp = new Float32Array(16);
        upsample2d(hp, x, 1, 1, 2, 2, 4, 4, { mode: "bilinear", alignCorners: false });
        a.expect(hp).toBeAllClose(new Float32Array([
            1, 1.25, 1.75, 2,
            1.5, 1.75, 2.25, 2.5,
            2.5, 2.75, 3.25, 3.5,
            3, 3.25, 3.75, 4,
        ]), 1e-5, 1e-5);

        // Real downsampling (4x4 -> 2x2) and identity copy
        const big4 = Float32Array.from({ length: 16 }, (_, i) => i);
        const dn = new Float32Array(4);
        upsample2d(dn, big4, 1, 1, 4, 4, 2, 2, { mode: "bilinear", alignCorners: false });
        a.expect(dn).toBeAllClose(new Float32Array([2.5, 4.5, 10.5, 12.5]), 1e-5, 1e-5);
        const same = new Float32Array(4);
        upsample2d(same, x, 1, 1, 2, 2, 2, 2, { mode: "bilinear" });
        a.expect(Array.from(same)).toEqual([1, 2, 3, 4]);

        // Inf preservation on 1x1 bilinear (HIGH #3)
        const infOut = new Float32Array(4);
        upsample2d(infOut, new Float32Array([Infinity]), 1, 1, 1, 1, 2, 2, { mode: "bilinear" });
        for (let i = 0; i < 4; i++) a.expect(infOut[i]).toBe(Infinity);

        // hOut == 1 with alignCorners
        const one = new Float32Array(1);
        upsample2d(one, x, 1, 1, 2, 2, 1, 1, { mode: "bilinear", alignCorners: true });
        a.expect(one[0]).toBe(1);
    });

    t.it("rejects bad mode, alignCorners with nearest, strict options, mismatch, overlap, SAB, immutable, detached", (a) => {
        const x = new Float32Array(4), o = new Float32Array(16);
        a.expect(() => upsample2d()).toThrow(/expected/i);
        a.expect(() => upsample2d(o, x, 1, 1, 2, 2, 4, 4, { mode: "cubic" })).toThrow(/mode/i);
        a.expect(() => upsample2d(o, x, 1, 1, 2, 2, 4, 4, { mode: null })).toThrow(TypeError);
        a.expect(() => upsample2d(o, x, 1, 1, 2, 2, 4, 4, { alignCorners: null })).toThrow(TypeError);
        a.expect(() => upsample2d(o, x, 1, 1, 2, 2, 4, 4, { mode: "nearest", alignCorners: true })).toThrow(/bilinear/i);
        // Hostile getter transferring buffers must throw detached TypeError, not UAF (CRITICAL #1)
        const ho = new Float32Array(16), hx = new Float32Array(4);
        a.expect(() => upsample2d(ho, hx, 1, 1, 2, 2, 4, 4, {
            get mode() { ho.buffer.transfer(); hx.buffer.transfer(); return "nearest"; },
        })).toThrow(/detached/i);
        a.expect(() => upsample2d(o, x, 1, 1, 2, 2, 4, 4, { bogus: 1 })).toThrow(/unknown option/i);
        a.expect(() => upsample2d(new Float32Array(3), x, 1, 1, 2, 2, 4, 4)).toThrow(/mismatch/i);
        a.expect(() => upsample2d(x, x, 1, 1, 2, 2, 2, 2)).toThrow(/overlap/i);
        const imm = new Float32Array(new ArrayBuffer(16).transferToImmutable());
        a.expect(() => upsample2d(imm, x, 1, 1, 2, 2, 2, 2)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(16);
        a.expect(() => upsample2d(new Float32Array(sab), x, 1, 1, 2, 2, 2, 2)).toThrow(TypeError);
        const det = new Float32Array(4);
        det.buffer.transfer();
        a.expect(() => upsample2d(det, x, 1, 1, 2, 2, 2, 2)).toThrow(TypeError);
    });
});

m.run();

// covers: contract dyna:nn.conv2d
import { conv2d } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-conv2d");

function refConv2d(x, w, bias, opts) {
    const { cIn, hIn, wIn, cOut, kh, kw, sh = 1, sw = 1, ph = 0, pw = 0, dh = 1, dw = 1, groups = 1 } = opts;
    const hOut = Math.floor((hIn + 2 * ph - dh * (kh - 1) - 1) / sh) + 1;
    const wOut = Math.floor((wIn + 2 * pw - dw * (kw - 1) - 1) / sw) + 1;
    const out = new Float32Array(cOut * hOut * wOut);
    const ciG = cIn / groups, coG = cOut / groups;
    for (let g = 0; g < groups; g++) {
        for (let oc = 0; oc < coG; oc++) {
            const co = g * coG + oc;
            for (let oy = 0; oy < hOut; oy++) {
                for (let ox = 0; ox < wOut; ox++) {
                    let acc = bias ? bias[co] : 0;
                    for (let ic = 0; ic < ciG; ic++) {
                        const ci = g * ciG + ic;
                        for (let ky = 0; ky < kh; ky++) {
                            const iy = oy * sh + ky * dh - ph;
                            if (iy < 0 || iy >= hIn) continue;
                            for (let kx = 0; kx < kw; kx++) {
                                const ix = ox * sw + kx * dw - pw;
                                if (ix < 0 || ix >= wIn) continue;
                                acc += x[(ci * hIn + iy) * wIn + ix] * w[((co * ciG + ic) * kh + ky) * kw + kx];
                            }
                        }
                    }
                    out[(co * hOut + oy) * wOut + ox] = acc;
                }
            }
        }
    }
    return out;
}

m.fn("conv2d", (t) => {
    t.it("matches reference for standard, 1x1, dilated, grouped, and depthwise 3x3/5x5 conv2d", (a) => {
        const cases = [
            { cIn: 2, hIn: 5, wIn: 6, cOut: 3, kh: 3, kw: 3, sh: 1, sw: 1, ph: 1, pw: 1, dh: 1, dw: 1, groups: 1 },
            { cIn: 3, hIn: 4, wIn: 5, cOut: 5, kh: 1, kw: 1, sh: 1, sw: 1, ph: 0, pw: 0, dh: 1, dw: 1, groups: 1 },
            { cIn: 2, hIn: 11, wIn: 11, cOut: 2, kh: 3, kw: 3, sh: 1, sw: 1, ph: 2, pw: 2, dh: 2, dw: 2, groups: 1 },
            { cIn: 4, hIn: 6, wIn: 6, cOut: 6, kh: 3, kw: 3, sh: 2, sw: 2, ph: 1, pw: 1, dh: 1, dw: 1, groups: 2 },
            { cIn: 3, hIn: 7, wIn: 7, cOut: 3, kh: 3, kw: 3, sh: 1, sw: 1, ph: 1, pw: 1, dh: 1, dw: 1, groups: 3 },
            { cIn: 2, hIn: 9, wIn: 9, cOut: 2, kh: 5, kw: 5, sh: 2, sw: 2, ph: 2, pw: 2, dh: 1, dw: 1, groups: 2 },
            { cIn: 32, hIn: 9, wIn: 9, cOut: 4, kh: 3, kw: 3, sh: 1, sw: 1, ph: 1, pw: 1, dh: 1, dw: 1, groups: 1 },
        ];
        for (const opts of cases) {
            const hOut = Math.floor((opts.hIn + 2 * opts.ph - opts.dh * (opts.kh - 1) - 1) / opts.sh) + 1;
            const wOut = Math.floor((opts.wIn + 2 * opts.pw - opts.dw * (opts.kw - 1) - 1) / opts.sw) + 1;
            const x = Float32Array.from({ length: opts.cIn * opts.hIn * opts.wIn }, (_, i) => Math.sin(i * 0.23));
            const w = Float32Array.from({ length: opts.cOut * (opts.cIn / opts.groups) * opts.kh * opts.kw }, (_, i) => Math.cos(i * 0.41));
            const b = Float32Array.from({ length: opts.cOut }, (_, i) => i * 0.1 - 0.15);
            const o = new Float32Array(opts.cOut * hOut * wOut);
            a.expect(conv2d(o, x, w, b, opts)).toBe(o);
            a.expect(o).toBeAllClose(refConv2d(x, w, b, opts), 1e-4, 1e-4);
            conv2d(o, x, w, null, opts);
            a.expect(o).toBeAllClose(refConv2d(x, w, null, opts), 1e-4, 1e-4);
        }
    });

    t.it("rejects unknown opts, bad groups, oversized kernel, overlap, detached, immutable, and SAB", (a) => {
        const opts = { cIn: 2, hIn: 3, wIn: 3, cOut: 2, kh: 2, kw: 2 };
        const x = new Float32Array(18), w = new Float32Array(16), o = new Float32Array(8);
        a.expect(() => conv2d(o, x, w, null, { ...opts, bogus: 1 })).toThrow(TypeError);
        a.expect(() => conv2d(o, x, w, null, { ...opts, groups: 3 })).toThrow(RangeError);
        a.expect(() => conv2d(o, x, w, null, { ...opts, kh: 5 })).toThrow(RangeError);
        a.expect(() => conv2d(x.subarray(0, 8), x, w, null, opts)).toThrow(RangeError);
        const det = new Float32Array(8); det.buffer.transfer();
        a.expect(() => conv2d(det, x, w, null, opts)).toThrow(TypeError);
        const imm = new Float32Array(new ArrayBuffer(32).transferToImmutable());
        a.expect(() => conv2d(imm, x, w, null, opts)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(32);
        a.expect(() => conv2d(new Float32Array(sab), x, w, null, opts)).toThrow(TypeError);
    });
});

m.run();

// covers: contract dyna:nn.conv1d
import { conv1d } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-conv1d");

function refConv1d(x, w, bias, opts) {
    const { cIn, lenIn, cOut, k, stride = 1, pad = 0, dilation = 1, groups = 1 } = opts;
    const lenOut = Math.floor((lenIn + 2 * pad - dilation * (k - 1) - 1) / stride) + 1;
    const out = new Float32Array(cOut * lenOut);
    const ciG = cIn / groups, coG = cOut / groups;
    for (let g = 0; g < groups; g++) {
        for (let oc = 0; oc < coG; oc++) {
            const cOutIdx = g * coG + oc;
            for (let ox = 0; ox < lenOut; ox++) {
                let acc = bias ? bias[cOutIdx] : 0;
                for (let ic = 0; ic < ciG; ic++) {
                    const cInIdx = g * ciG + ic;
                    for (let ki = 0; ki < k; ki++) {
                        const ix = ox * stride + ki * dilation - pad;
                        if (ix >= 0 && ix < lenIn) {
                            acc += x[cInIdx * lenIn + ix] * w[(cOutIdx * ciG + ic) * k + ki];
                        }
                    }
                }
                out[cOutIdx * lenOut + ox] = acc;
            }
        }
    }
    return out;
}

m.fn("conv1d", (t) => {
    t.it("matches reference for standard, 1x1, dilated, grouped, and depthwise conv1d", (a) => {
        const cases = [
            { cIn: 3, lenIn: 17, cOut: 4, k: 3, stride: 1, pad: 1, dilation: 1, groups: 1 },
            { cIn: 4, lenIn: 12, cOut: 6, k: 1, stride: 1, pad: 0, dilation: 1, groups: 1 },
            { cIn: 2, lenIn: 75, cOut: 3, k: 3, stride: 1, pad: 2, dilation: 2, groups: 1 },
            { cIn: 4, lenIn: 13, cOut: 6, k: 3, stride: 2, pad: 1, dilation: 1, groups: 2 },
            { cIn: 4, lenIn: 15, cOut: 4, k: 5, stride: 2, pad: 2, dilation: 1, groups: 4 },
        ];
        for (const opts of cases) {
            const lenOut = Math.floor((opts.lenIn + 2 * opts.pad - opts.dilation * (opts.k - 1) - 1) / opts.stride) + 1;
            const x = Float32Array.from({ length: opts.cIn * opts.lenIn }, (_, i) => Math.sin(i * 0.3));
            const w = Float32Array.from({ length: opts.cOut * (opts.cIn / opts.groups) * opts.k }, (_, i) => Math.cos(i * 0.5));
            const b = Float32Array.from({ length: opts.cOut }, (_, i) => (i - 1) * 0.25);
            const o = new Float32Array(opts.cOut * lenOut);
            a.expect(conv1d(o, x, w, b, opts)).toBe(o);
            a.expect(o).toBeAllClose(refConv1d(x, w, b, opts), 1e-4, 1e-4);
            conv1d(o, x, w, null, opts);
            a.expect(o).toBeAllClose(refConv1d(x, w, null, opts), 1e-4, 1e-4);
        }
    });

    t.it("supports non-zero byteOffset subarrays and rejects invalid args/overlap/immutable/SAB", (a) => {
        const opts = { cIn: 2, lenIn: 5, cOut: 2, k: 3, pad: 1 };
        const px = new Float32Array(12), pw = new Float32Array(14), po = new Float32Array(12);
        const x = px.subarray(2, 12), w = pw.subarray(2, 14), o = po.subarray(2, 12);
        po[0] = 777; po[1] = 888;
        for (let i = 0; i < 10; i++) x[i] = i - 3;
        for (let i = 0; i < 12; i++) w[i] = 0.5;
        conv1d(o, x, w, null, opts);
        a.expect(o).toBeAllClose(refConv1d(x, w, null, opts), 1e-4, 1e-4);
        a.expect(po[0]).toBe(777);
        a.expect(po[1]).toBe(888);
        a.expect(() => conv1d(w.subarray(0, 10), x, w, null, opts)).toThrow(RangeError);
        a.expect(() => conv1d(o, x, w, o.subarray(0, 2), opts)).toThrow(RangeError);

        a.expect(() => conv1d(o, x, w, null, { ...opts, bogus: 1 })).toThrow(TypeError);
        a.expect(() => conv1d(o, x, w, null, undefined)).toThrow(TypeError);
        a.expect(() => conv1d(o, x, w, null, { ...opts, groups: 3 })).toThrow(RangeError);
        a.expect(() => conv1d(o, x, w, null, { cIn: 2, lenIn: 2, cOut: 2, k: 5 })).toThrow(RangeError);
        a.expect(() => conv1d(x, x, w, null, opts)).toThrow(RangeError);
        const det = new Float32Array(10); det.buffer.transfer();
        a.expect(() => conv1d(det, x, w, null, opts)).toThrow(TypeError);
        const imm = new Float32Array(new ArrayBuffer(40).transferToImmutable());
        a.expect(() => conv1d(imm, x, w, null, opts)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(40);
        a.expect(() => conv1d(new Float32Array(sab), x, w, null, opts)).toThrow(TypeError);
    });
});

m.run();

// covers: contract dyna:nn.groupnorm
import { groupnorm } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-groupnorm");

function refGroupnorm(x, g, b, n, c, sp, groups, eps = 1e-5) {
    const out = new Float32Array(n * c * sp);
    const cg = c / groups, gsz = cg * sp;
    for (let bi = 0; bi < n; bi++) {
        for (let gi = 0; gi < groups; gi++) {
            const base = (bi * c + gi * cg) * sp;
            let mean = 0;
            for (let i = 0; i < gsz; i++) mean += x[base + i];
            mean /= gsz;
            let v = 0;
            for (let i = 0; i < gsz; i++) { const d = x[base + i] - mean; v += d * d; }
            const inv = 1 / Math.sqrt(v / gsz + eps);
            for (let lc = 0; lc < cg; lc++) {
                const ch = gi * cg + lc;
                const gv = g ? g[ch] : 1, bv = b ? b[ch] : 0;
                for (let s = 0; s < sp; s++) out[base + lc * sp + s] = (x[base + lc * sp + s] - mean) * inv * gv + bv;
            }
        }
    }
    return out;
}

m.fn("groupnorm", (t) => {
    t.it("matches reference with/without affine params, large values, and supports in-place", (a) => {
        const n = 2, c = 4, sp = 5, groups = 2;
        const x = Float32Array.from({ length: n * c * sp }, (_, i) => Math.sin(i * 0.7) * 3);
        const g = new Float32Array([1, 2, 0.5, 1.5]);
        const b = new Float32Array([-0.5, 0.25, 1, -1]);
        const o = new Float32Array(x.length);
        a.expect(groupnorm(o, x, g, b, n, c, sp, groups, 1e-5)).toBe(o);
        a.expect(o).toBeAllClose(refGroupnorm(x, g, b, n, c, sp, groups, 1e-5), 1e-5, 1e-5);
        groupnorm(o, x, null, null, n, c, sp, groups);
        a.expect(o).toBeAllClose(refGroupnorm(x, null, null, n, c, sp, groups), 1e-5, 1e-5);

        const big = new Float32Array([1e20, 2e20, 3e20, 4e20]);
        groupnorm(big, big, null, null, 1, 2, 2, 1, 1e-5);
        a.expect(big).toBeAllClose(new Float32Array([-1.3416408, -0.4472136, 0.4472136, 1.3416408]), 1e-5, 1e-5);
        groupnorm(o, x, g, null, n, c, sp, groups, 1e-5);
        a.expect(o).toBeAllClose(refGroupnorm(x, g, null, n, c, sp, groups, 1e-5), 1e-5, 1e-5);
        groupnorm(o, x, null, b, n, c, sp, groups, 1e-5);
        a.expect(o).toBeAllClose(refGroupnorm(x, null, b, n, c, sp, groups, 1e-5), 1e-5, 1e-5);
        groupnorm(new Float32Array(0), new Float32Array(0), null, null, 0, c, sp, groups, 1e-5);
        groupnorm(new Float32Array(0), new Float32Array(0), null, null, 1, c, 0, groups, 1e-5);
    });

    t.it("rejects bad groups, eps underflow, partial overlap, detached, immutable, and SAB", (a) => {
        const x = new Float32Array(12), o = new Float32Array(12);
        a.expect(() => groupnorm(o, x, null, null, 1, 4, 3, 3)).toThrow(RangeError);
        a.expect(() => groupnorm(o, x, null, null, 1, 4, 3, 2, 1e-46)).toThrow(RangeError);
        a.expect(() => groupnorm(o, x, null, null, 1, 4, 3, 2, NaN)).toThrow(RangeError);
        a.expect(() => groupnorm(o, x, null, null, 1, 4, 3, 2, Infinity)).toThrow(RangeError);
        a.expect(() => groupnorm(o, x, new Float32Array(2), null, 1, 4, 3, 2)).toThrow(RangeError);
        a.expect(() => groupnorm(o, x, o.subarray(0, 4), null, 1, 4, 3, 2)).toThrow(RangeError);
        a.expect(() => groupnorm(o, x, null, o.subarray(0, 4), 1, 4, 3, 2)).toThrow(RangeError);
        const sh = new Float32Array(16);
        a.expect(() => groupnorm(sh.subarray(0, 12), sh.subarray(4, 16), null, null, 1, 4, 3, 2)).toThrow(RangeError);
        const det = new Float32Array(12); det.buffer.transfer();
        a.expect(() => groupnorm(det, x, null, null, 1, 4, 3, 2)).toThrow(TypeError);
        const imm = new Float32Array(new ArrayBuffer(48).transferToImmutable());
        a.expect(() => groupnorm(imm, x, null, null, 1, 4, 3, 2)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(48);
        a.expect(() => groupnorm(new Float32Array(sab), x, null, null, 1, 4, 3, 2)).toThrow(TypeError);
    });
});

m.run();

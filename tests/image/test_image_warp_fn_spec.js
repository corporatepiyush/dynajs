// covers: contract dyna:image.* -- warpPerspective, remap, pyrDown, bilateralFilter, guidedFilter against scalar models
import { describeModule, verify } from "dyna:test";
import * as I from "dyna:image";

const m = describeModule("dyna:image");
const swallow = (p) => { if (p && typeof p.catch === "function") p.catch(() => {}); return p; };

let seed = 0x5be0cd19;
function rnd() {
    seed ^= seed << 13; seed >>>= 0;
    seed ^= seed >>> 17;
    seed ^= seed << 5; seed >>>= 0;
    return seed / 4294967296;
}
const bytes = (n) => { const a = new Uint8Array(n); for (let i = 0; i < n; i++) a[i] = (rnd() * 256) | 0; return a; };
const floats = (n, lo = -2, hi = 2) => { const a = new Float32Array(n); for (let i = 0; i < n; i++) a[i] = lo + rnd() * (hi - lo); return a; };
const clamp = (v, n) => (v < 0 ? 0 : v >= n ? n - 1 : v);
const store = (kind, v) => { if (kind === "u8") { const r = Math.floor(v + 0.5); return r < 0 ? 0 : r > 255 ? 255 : r; } return Math.fround(v); };
const kindOf = (a) => (a instanceof Uint8Array ? "u8" : "f32");

function sample(src, sw, sh, sx, sy) {
    if (!(sx >= 0 && sx <= sw - 1 && sy >= 0 && sy <= sh - 1)) return null;
    const x0 = Math.floor(sx), y0 = Math.floor(sy), x1 = x0 + 1 < sw ? x0 + 1 : sw - 1, y1 = y0 + 1 < sh ? y0 + 1 : sh - 1, wx = sx - x0, wy = sy - y0;
    const a = src[y0 * sw + x0], b = src[y0 * sw + x1], c = src[y1 * sw + x0], d = src[y1 * sw + x1];
    return (a * (1 - wx) + b * wx) * (1 - wy) + (c * (1 - wx) + d * wx) * wy;
}
const same = (kind, got, want, tol) => got.length === want.length && got.every((g, i) => Math.abs(g - want[i]) <= tol);

m.fn("warpPerspective", (t) => {
    const refWarp = (src, sw, sh, dw, dh, M, fill) => {
        const k = kindOf(src), out = k === "u8" ? new Uint8Array(dw * dh) : new Float32Array(dw * dh);
        for (let y = 0; y < dh; y++)
            for (let x = 0; x < dw; x++) {
                const u = M[0] * x + M[1] * y + M[2], v = M[3] * x + M[4] * y + M[5], q = M[6] * x + M[7] * y + M[8];
                const val = q !== 0 ? sample(src, sw, sh, u / q, v / q) : null;
                out[y * dw + x] = store(k, val === null ? fill : val);
            }
        return out;
    };
    t.it("matches a scalar model for identity, shift, scale, rotation and perspective matrices", async (a) => {
        const mats = [[1, 0, 0, 0, 1, 0, 0, 0, 1], [1, 0, 2.5, 0, 1, -1.5, 0, 0, 1], [0.5, 0, 0, 0, 0.5, 0, 0, 0, 1], [0.8, -0.6, 5, 0.6, 0.8, -2, 0, 0, 1], [1, 0.1, 0, 0, 1, 0, 0.01, 0.005, 1]];
        for (const M of mats)
            for (const [sw, sh, dw, dh] of [[1, 1, 1, 1], [9, 7, 9, 7], [16, 12, 20, 9]])
                for (const src of [bytes(sw * sh), floats(sw * sh)]) {
                    const o = src instanceof Uint8Array ? new Uint8Array(dw * dh) : new Float32Array(dw * dh);
                    a.expect(await I.warpPerspective(o, src, sw, sh, dw, dh, Float64Array.from(M), 7)).toBe(o);
                    a.expect(same(kindOf(src), o, refWarp(src, sw, sh, dw, dh, M, 7), kindOf(src) === "u8" ? 1 : 1e-4)).toBe(true);
                }
    });
    t.it("the identity copies the image and the fill shows outside, and q = 0 fills", async (a) => {
        const w = 6, h = 5, src = bytes(w * h), o = new Uint8Array(w * h);
        await I.warpPerspective(o, src, w, h, w, h, Float64Array.from([1, 0, 0, 0, 1, 0, 0, 0, 1]));
        a.expect(Array.from(o)).toEqual(Array.from(src));
        await I.warpPerspective(o, src, w, h, w, h, Float64Array.from([1, 0, 100, 0, 1, 0, 0, 0, 1]), 99);
        a.expect(o.every((v) => v === 99)).toBe(true);
        await I.warpPerspective(o, src, w, h, w, h, Float64Array.from([1, 0, 0, 0, 1, 0, 0, 0, 0]), 5);
        a.expect(o.every((v) => v === 5)).toBe(true);
    });
    t.it("rounds halves up for u8 output and keeps float output exact", async (a) => {
        const o = new Uint8Array(3), half = Float64Array.from([1, 0, 0.5, 0, 1, 0, 0, 0, 1]);
        await I.warpPerspective(o, Uint8Array.from([0, 1, 2, 3]), 4, 1, 3, 1, half);
        a.expect(Array.from(o)).toEqual([1, 2, 3]);
        const f = new Float32Array(3);
        await I.warpPerspective(f, Float32Array.from([0, 1, 2, 3]), 4, 1, 3, 1, half);
        a.expect(Array.from(f)).toEqual([0.5, 1.5, 2.5]);
    });
    t.it("rejects a wrong matrix, sizes, types, overlap and hostile arguments", async (a) => {
        const M = new Float64Array(9), o = new Uint8Array(4), s = new Uint8Array(9);
        await a.rejects(I.warpPerspective(o, s, 3, 3, 2, 2, new Float64Array(8)), RangeError);
        await a.rejects(I.warpPerspective(o, s, 3, 3, 2, 2, new Float32Array(9)), TypeError);
        await a.rejects(I.warpPerspective(o, s, 3, 3, 3, 2, M), RangeError);
        await a.rejects(I.warpPerspective(o, s, 4, 3, 2, 2, M), RangeError);
        await a.rejects(I.warpPerspective(new Float32Array(4), s, 3, 3, 2, 2, M), TypeError);
        await a.rejects(I.warpPerspective(o, s, 3, 3, 2, 2, M, NaN));
        await a.rejects(I.warpPerspective(o, s, 3, 3, 2, 2), TypeError);
        await a.rejects(I.warpPerspective(new Uint8Array(s.buffer, 0, 4), s, 3, 3, 2, 2, M), RangeError);
        verify.hostileArgs(a, (v) => swallow(I.warpPerspective(new Uint8Array(4), v, 3, 3, 2, 2, M)));
    });
});

m.fn("remap", (t) => {
    t.it("matches a scalar model with random maps including out-of-range and NaN", async (a) => {
        for (const [sw, sh, dw, dh] of [[1, 1, 3, 2], [8, 6, 8, 6], [10, 7, 5, 9]])
            for (const src of [bytes(sw * sh), floats(sw * sh)]) {
                const n = dw * dh, mx = floats(n, -2, sw + 1), my = floats(n, -2, sh + 1);
                mx[0] = NaN;
                const o = src instanceof Uint8Array ? new Uint8Array(n) : new Float32Array(n);
                a.expect(await I.remap(o, src, sw, sh, dw, dh, mx, my, 3)).toBe(o);
                for (let i = 0; i < n; i++) {
                    const v = sample(src, sw, sh, mx[i], my[i]);
                    const want = store(kindOf(src), v === null ? 3 : v);
                    a.expect(Math.abs(o[i] - want) <= (kindOf(src) === "u8" ? 1 : 1e-4)).toBe(true);
                }
            }
    });
    t.it("integer maps copy exact pixels and the fill defaults to 0", async (a) => {
        const w = 5, h = 4, src = bytes(w * h), mx = new Float32Array(w * h), my = new Float32Array(w * h), o = new Uint8Array(w * h);
        for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) { mx[y * w + x] = w - 1 - x; my[y * w + x] = y; }
        await I.remap(o, src, w, h, w, h, mx, my);
        for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) a.expect(o[y * w + x]).toBe(src[y * w + w - 1 - x]);
        mx.fill(-1);
        await I.remap(o, src, w, h, w, h, mx, my);
        a.expect(o.every((v) => v === 0)).toBe(true);
    });
    t.it("rejects wrong map sizes, types, sizes, overlap and hostile arguments", async (a) => {
        const o = new Uint8Array(4), s = new Uint8Array(9), mx = new Float32Array(4), my = new Float32Array(4);
        await a.rejects(I.remap(o, s, 3, 3, 2, 2, new Float32Array(3), my), RangeError);
        await a.rejects(I.remap(o, s, 3, 3, 2, 2, mx, new Float32Array(5)), RangeError);
        await a.rejects(I.remap(o, s, 3, 3, 2, 2, new Float64Array(4), my), TypeError);
        await a.rejects(I.remap(o, s, 4, 3, 2, 2, mx, my), RangeError);
        await a.rejects(I.remap(new Float32Array(4), s, 3, 3, 2, 2, mx, my), TypeError);
        await a.rejects(I.remap(new Uint8Array(mx.buffer), s, 3, 3, 2, 2, mx, my), RangeError);
        await a.rejects(I.remap(o, s, 3, 3, 2, 2, mx), TypeError);
        verify.hostileArgs(a, (v) => swallow(I.remap(new Uint8Array(4), v, 3, 3, 2, 2, mx, my)));
    });
});

m.fn("pyrDown", (t) => {
    const refPyr = (src, w, h) => {
        const ow = (w + 1) >> 1, oh = (h + 1) >> 1, k = [1, 4, 6, 4, 1], u8 = src instanceof Uint8Array, out = u8 ? new Uint8Array(ow * oh) : new Float32Array(ow * oh);
        for (let y = 0; y < oh; y++)
            for (let x = 0; x < ow; x++) {
                let s = 0;
                for (let j = 0; j < 5; j++) for (let i = 0; i < 5; i++) s += k[j] * k[i] * src[clamp(2 * y + j - 2, h) * w + clamp(2 * x + i - 2, w)];
                out[y * ow + x] = u8 ? (s + 128) >> 8 : Math.fround(s / 256);
            }
        return out;
    };
    t.it("matches the integer and float models over awkward shapes", async (a) => {
        for (const [w, h] of [[1, 1], [1, 5], [5, 1], [2, 2], [3, 3], [8, 6], [17, 13], [64, 33]])
            for (const src of [bytes(w * h), floats(w * h)]) {
                const o = src instanceof Uint8Array ? new Uint8Array(((w + 1) >> 1) * ((h + 1) >> 1)) : new Float32Array(((w + 1) >> 1) * ((h + 1) >> 1));
                a.expect(await I.pyrDown(o, src, w, h)).toBe(o);
                a.expect(same(kindOf(src), o, refPyr(src, w, h), kindOf(src) === "u8" ? 0 : 1e-5)).toBe(true);
            }
    });
    t.it("keeps a constant image constant and halves the size rounding up", async (a) => {
        const o = new Uint8Array(4 * 3);
        await I.pyrDown(o, new Uint8Array(7 * 5).fill(123), 7, 5);
        a.expect(o.every((v) => v === 123)).toBe(true);
    });
    t.it("rejects wrong output size, mixed types, overlap and hostile arguments", async (a) => {
        const s = new Uint8Array(9);
        await a.rejects(I.pyrDown(new Uint8Array(3), s, 3, 3), RangeError);
        await a.rejects(I.pyrDown(new Float32Array(4), s, 3, 3), TypeError);
        await a.rejects(I.pyrDown(new Uint8Array(4), new Float64Array(9), 3, 3), TypeError);
        await a.rejects(I.pyrDown(new Uint8Array(s.buffer, 0, 4), s, 3, 3), RangeError);
        await a.rejects(I.pyrDown(new Uint8Array(4), s, 3), TypeError);
        verify.hostileArgs(a, (v) => swallow(I.pyrDown(new Uint8Array(4), v, 3, 3)));
    });
});

m.fn("bilateralFilter", (t) => {
    const refBil = (src, w, h, r, ss, sc) => {
        const out = new Uint8Array(w * h);
        for (let y = 0; y < h; y++)
            for (let x = 0; x < w; x++) {
                let num = 0, den = 0;
                const c = src[y * w + x];
                for (let j = Math.max(0, y - r); j <= Math.min(h - 1, y + r); j++)
                    for (let i = Math.max(0, x - r); i <= Math.min(w - 1, x + r); i++) {
                        const dx = i - x, dy = j - y, d = src[j * w + i] - c, wt = Math.exp(-(dx * dx + dy * dy) / (2 * ss * ss)) * Math.exp(-(d * d) / (2 * sc * sc));
                        num += wt * src[j * w + i]; den += wt;
                    }
                out[y * w + x] = Math.floor(num / den + 0.5);
            }
        return out;
    };
    t.it("matches a scalar model over shapes, radii and sigmas (within 1 level)", async (a) => {
        for (const [w, h] of [[1, 1], [1, 6], [6, 1], [5, 5], [13, 9], [24, 16]])
            for (const [r, ss, sc] of [[1, 1, 10], [2, 2, 30], [3, 5, 100], [15, 8, 50]]) {
                const src = bytes(w * h), o = new Uint8Array(w * h);
                a.expect(await I.bilateralFilter(o, src, w, h, r, ss, sc)).toBe(o);
                a.expect(same("u8", o, refBil(src, w, h, r, ss, sc), 1)).toBe(true);
            }
    });
    t.it("keeps constant images, smooths noise and preserves a strong step edge", async (a) => {
        const w = 20, h = 20, o = new Uint8Array(w * h);
        await I.bilateralFilter(o, new Uint8Array(w * h).fill(77), w, h, 3, 3, 20);
        a.expect(o.every((v) => v === 77)).toBe(true);
        const step = new Uint8Array(w * h);
        for (let y = 0; y < h; y++) for (let x = 10; x < w; x++) step[y * w + x] = 200;
        await I.bilateralFilter(o, step, w, h, 3, 3, 10);
        a.expect(o[5 * w + 9] < 5).toBe(true);
        a.expect(o[5 * w + 10] > 195).toBe(true);
    });
    t.it("rejects wrong radius, sigmas, sizes, types, overlap and hostile arguments", async (a) => {
        const o = new Uint8Array(12), s = new Uint8Array(12);
        await a.rejects(I.bilateralFilter(o, s, 3, 4, 0, 1, 1), RangeError);
        await a.rejects(I.bilateralFilter(o, s, 3, 4, 16, 1, 1), RangeError);
        await a.rejects(I.bilateralFilter(o, s, 3, 4, 1, 0, 1), RangeError);
        await a.rejects(I.bilateralFilter(o, s, 3, 4, 1, 1, -1), RangeError);
        await a.rejects(I.bilateralFilter(o, s, 3, 4, 1, NaN, 1));
        await a.rejects(I.bilateralFilter(o, s, 4, 4, 1, 1, 1), RangeError);
        await a.rejects(I.bilateralFilter(o, new Float32Array(12), 3, 4, 1, 1, 1), TypeError);
        await a.rejects(I.bilateralFilter(o, new Uint8Array(o.buffer), 3, 4, 1, 1, 1), RangeError);
        verify.hostileArgs(a, (v) => swallow(I.bilateralFilter(new Uint8Array(12), v, 3, 4, 1, 1, 1)));
    });
});

m.fn("guidedFilter", (t) => {
    const refGuided = (g, p, w, h, r, eps) => {
        const mean = (f) => { const o = new Float64Array(w * h); for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) { let s = 0, n = 0; for (let j = Math.max(0, y - r); j <= Math.min(h - 1, y + r); j++) for (let i = Math.max(0, x - r); i <= Math.min(w - 1, x + r); i++) { s += f[j * w + i]; n++; } o[y * w + x] = s / n; } return o; };
        const gf = Float64Array.from(g), pf = Float64Array.from(p), mi = mean(gf), mp = mean(pf), mii = mean(gf.map((v) => v * v)), mip = mean(gf.map((v, i) => v * pf[i]));
        const a = new Float64Array(w * h), b = new Float64Array(w * h);
        for (let i = 0; i < w * h; i++) { const v = mii[i] - mi[i] * mi[i], c = mip[i] - mi[i] * mp[i]; a[i] = c / (v + eps); b[i] = mp[i] - a[i] * mi[i]; }
        const ma = mean(a), mb = mean(b);
        return Float32Array.from(gf, (v, i) => ma[i] * v + mb[i]);
    };
    t.it("matches a scalar model for u8 and f32 guides and sources over shapes and radii", async (a) => {
        for (const [w, h] of [[1, 1], [1, 6], [6, 1], [5, 5], [12, 9], [20, 14]])
            for (const r of [0, 1, 3])
                for (const eps of [0.01, 25, 1000]) {
                    const g = bytes(w * h), p = floats(w * h, 0, 255), o = new Float32Array(w * h);
                    a.expect(await I.guidedFilter(o, g, p, w, h, r, eps)).toBe(o);
                    const want = refGuided(g, p, w, h, r, eps);
                    a.expect(same("f32", o, want, 2e-3 * 255 + 1e-3)).toBe(true);
                    const gf = floats(w * h, 0, 255), pu = bytes(w * h), o2 = new Float32Array(w * h);
                    await I.guidedFilter(o2, gf, pu, w, h, r, eps);
                    a.expect(same("f32", o2, refGuided(gf, pu, w, h, r, eps), 2e-3 * 255 + 1e-3)).toBe(true);
                }
    });
    t.it("with guide equal to the source and tiny eps it is nearly the identity, and a huge eps gives the box mean", async (a) => {
        const w = 16, h = 12, p = floats(w * h, 0, 100), o = new Float32Array(w * h);
        await I.guidedFilter(o, p, p, w, h, 2, 1e-9);
        a.expect(same("f32", o, p, 1e-3)).toBe(true);
        const gg = bytes(w * h);
        await I.guidedFilter(o, gg, p, w, h, 2, 1e12);
        a.expect(same("f32", o, refGuided(gg, p, w, h, 2, 1e12), 5e-3)).toBe(true);
    });
    t.it("a window whose variance plus eps is below 1 still filters with the true coefficient", async (a) => {
        const w = 12, h = 9, g = floats(w * h, 0, 0.2), p = new Float32Array(w * h), o = new Float32Array(w * h);
        for (let i = 0; i < p.length; i++) p[i] = 3 * g[i];
        await I.guidedFilter(o, g, p, w, h, 2, 1e-6);
        a.expect(same("f32", o, refGuided(g, p, w, h, 2, 1e-6), 1e-3)).toBe(true);
    });
    t.it("eps 0 on a flat region gives the box mean, never NaN", async (a) => {
        const w = 8, h = 8, o = new Float32Array(w * h), g = new Float32Array(w * h).fill(5), p = new Float32Array(w * h).fill(7);
        await I.guidedFilter(o, g, p, w, h, 2, 0);
        a.expect(Array.from(o).every((v) => Math.abs(v - 7) < 1e-4)).toBe(true);
    });
    t.it("rejects wrong radius, eps, sizes, types, overlap and hostile arguments", async (a) => {
        const o = new Float32Array(12), g = new Uint8Array(12), s = new Float32Array(12);
        await a.rejects(I.guidedFilter(o, g, s, 3, 4, 1024, 1), RangeError);
        await a.rejects(I.guidedFilter(o, g, s, 3, 4, 1, -1), RangeError);
        await a.rejects(I.guidedFilter(o, g, s, 3, 4, 1, NaN));
        await a.rejects(I.guidedFilter(o, g, new Float32Array(11), 3, 4, 1, 1), RangeError);
        await a.rejects(I.guidedFilter(o, new Uint8Array(11), s, 3, 4, 1, 1), RangeError);
        await a.rejects(I.guidedFilter(new Uint8Array(12), g, s, 3, 4, 1, 1), TypeError);
        await a.rejects(I.guidedFilter(o, new Float64Array(12), s, 3, 4, 1, 1), TypeError);
        await a.rejects(I.guidedFilter(o, g, new Float32Array(o.buffer), 3, 4, 1, 1), RangeError);
        await a.rejects(I.guidedFilter(o, g, s, 3, 4, 1), TypeError);
        verify.hostileArgs(a, (v) => swallow(I.guidedFilter(new Float32Array(12), v, s, 3, 4, 1, 1)));
    });
});

await m.run();

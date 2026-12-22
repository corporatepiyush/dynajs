// covers: contract dyna:image.* -- adaptiveThreshold, equalizeHistLut, clahe against scalar models
import { describeModule, verify } from "dyna:test";
import * as I from "dyna:image";

const m = describeModule("dyna:image");
const swallow = (p) => { if (p && typeof p.catch === "function") p.catch(() => {}); return p; };

let seed = 0x510e527f;
function rnd() {
    seed ^= seed << 13; seed >>>= 0;
    seed ^= seed >>> 17;
    seed ^= seed << 5; seed >>>= 0;
    return seed / 4294967296;
}
const bytes = (n) => { const a = new Uint8Array(n); for (let i = 0; i < n; i++) a[i] = (rnd() * 256) | 0; return a; };
const histOf = (src) => { const h = new Uint32Array(256); for (const v of src) h[v]++; return h; };
const SHAPES = [[1, 1], [1, 7], [7, 1], [4, 4], [9, 6], [17, 13], [33, 20]];

function refAdaptive(src, w, h, r, param, method) {
    const out = new Uint8Array(w * h);
    for (let y = 0; y < h; y++)
        for (let x = 0; x < w; x++) {
            let sum = 0, sq = 0, n = 0;
            for (let j = Math.max(0, y - r); j <= Math.min(h - 1, y + r); j++)
                for (let i = Math.max(0, x - r); i <= Math.min(w - 1, x + r); i++) { const v = src[j * w + i]; sum += v; sq += v * v; n++; }
            const v = src[y * w + x];
            let on;
            if (method === "sauvola") {
                const mean = sum / n, variance = sq / n - mean * mean, sd = Math.sqrt(variance > 0 ? variance : 0);
                on = v > mean * (1 + param * (sd / 128 - 1));
            } else on = v * n > sum - param * n;
            out[y * w + x] = on ? 255 : 0;
        }
    return out;
}

function refEqualize(hist) {
    let total = 0, first = 0, f = -1;
    for (let i = 0; i < 256; i++) { total += hist[i]; if (f < 0 && hist[i]) { f = i; first = hist[i]; } }
    const lut = new Uint8Array(256);
    if (f < 0 || total === first) { for (let i = 0; i < 256; i++) lut[i] = i; return lut; }
    const den = total - first;
    let cdf = 0;
    for (let i = 0; i < 256; i++) { cdf += hist[i]; lut[i] = i < f ? 0 : Math.floor(((cdf - first) * 255 + Math.floor(den / 2)) / den); }
    return lut;
}

function refClahe(src, w, h, tc, tr, clip) {
    const luts = [];
    for (let t = 0; t < tc * tr; t++) {
        const tx = t % tc, ty = (t / tc) | 0, hist = new Uint32Array(256);
        let area = 0;
        for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) if (Math.floor((y * tr) / h) === ty && Math.floor((x * tc) / w) === tx) { hist[src[y * w + x]]++; area++; }
        const lim = Math.max(1, Math.floor((clip * area) / 256));
        let excess = 0;
        for (let i = 0; i < 256; i++) if (hist[i] > lim) { excess += hist[i] - lim; hist[i] = lim; }
        for (let i = 0; i < 256; i++) hist[i] += Math.floor(excess / 256) + (i < excess % 256 ? 1 : 0);
        luts.push(refEqualize(hist));
    }
    const out = new Uint8Array(w * h), tw = w / tc, th = h / tr;
    for (let y = 0; y < h; y++) {
        let fy = (y + 0.5) / th - 0.5; fy = fy < 0 ? 0 : fy > tr - 1 ? tr - 1 : fy;
        const y0 = Math.floor(fy), y1 = y0 + 1 < tr ? y0 + 1 : tr - 1, wy = fy - y0;
        for (let x = 0; x < w; x++) {
            let fx = (x + 0.5) / tw - 0.5; fx = fx < 0 ? 0 : fx > tc - 1 ? tc - 1 : fx;
            const x0 = Math.floor(fx), x1 = x0 + 1 < tc ? x0 + 1 : tc - 1, wx = fx - x0, v = src[y * w + x];
            const a = luts[y0 * tc + x0][v], b = luts[y0 * tc + x1][v], c = luts[y1 * tc + x0][v], d = luts[y1 * tc + x1][v];
            const top = a + (b - a) * wx, bot = c + (d - c) * wx, r = Math.floor(top + (bot - top) * wy + 0.5);
            out[y * w + x] = r < 0 ? 0 : r > 255 ? 255 : r;
        }
    }
    return out;
}

m.fn("adaptiveThreshold", (t) => {
    t.it("matches a scalar model for mean and sauvola over shapes, radii and parameters", async (a) => {
        for (const method of ["mean", "sauvola"])
            for (const [w, h] of SHAPES)
                for (const r of [0, 1, 3, 20])
                    for (const param of method === "mean" ? [0, 5, -3] : [0.2, 0.5]) {
                        const src = bytes(w * h), o = new Uint8Array(w * h);
                        a.expect(await I.adaptiveThreshold(o, src, w, h, r, param, method)).toBe(o);
                        a.expect(Array.from(o)).toEqual(Array.from(refAdaptive(src, w, h, r, param, method)));
                    }
    });
    t.it("separates dark text from an unevenly lit page", async (a) => {
        const w = 40, h = 20, src = new Uint8Array(w * h);
        for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) src[y * w + x] = 100 + x * 3 + (x % 5 === 0 ? -60 : 0);
        const o = new Uint8Array(w * h);
        await I.adaptiveThreshold(o, src, w, h, 4, 10, "mean");
        let ink = 0;
        for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) if (x % 5 === 0 && x > 5 && x < 35) ink += o[y * w + x] === 0 ? 1 : 0;
        a.expect(ink > 0).toBe(true);
    });
    t.it("rejects a wrong method, radius, sizes, types, overlap and hostile arguments", async (a) => {
        const o = new Uint8Array(12), s = new Uint8Array(12);
        await a.rejects(I.adaptiveThreshold(o, s, 3, 4, 1, 0, "gauss"), RangeError);
        await a.rejects(I.adaptiveThreshold(o, s, 3, 4, 1, 0, 3), TypeError);
        await a.rejects(I.adaptiveThreshold(o, s, 3, 4, 1024, 0, "mean"), RangeError);
        await a.rejects(I.adaptiveThreshold(o, s, 3, 4, 1, NaN, "mean"));
        await a.rejects(I.adaptiveThreshold(o, s, 4, 4, 1, 0, "mean"), RangeError);
        await a.rejects(I.adaptiveThreshold(o, new Float32Array(12), 3, 4, 1, 0, "mean"), TypeError);
        await a.rejects(I.adaptiveThreshold(o, new Uint8Array(o.buffer), 3, 4, 1, 0, "mean"), RangeError);
        await a.rejects(I.adaptiveThreshold(o, s, 3, 4, 1, 0), TypeError);
        const imm = new Uint8Array(new ArrayBuffer(12).transferToImmutable());
        await a.rejects(I.adaptiveThreshold(imm, s, 3, 4, 1, 0, "mean"), TypeError);
        const sab = new SharedArrayBuffer(12);
        await a.rejects(I.adaptiveThreshold(new Uint8Array(sab), s, 3, 4, 1, 0, "mean"), TypeError);
        await a.rejects(I.adaptiveThreshold(o, new Uint8Array(sab), 3, 4, 1, 0, "mean"), TypeError);
        verify.hostileArgs(a, (v) => swallow(I.adaptiveThreshold(new Uint8Array(12), v, 3, 4, 1, 0, "mean")));
    });
});

m.fn("equalizeHistLut", (t) => {
    t.it("matches the cdf model on random histograms and returns lut", (a) => {
        for (let k = 0; k < 40; k++) {
            const hist = histOf(bytes(1 + ((rnd() * 4000) | 0))), lut = new Uint8Array(256);
            a.expect(I.equalizeHistLut(lut, hist)).toBe(lut);
            a.expect(Array.from(lut)).toEqual(Array.from(refEqualize(hist)));
        }
    });
    t.it("is the identity for an empty or single-level histogram and spans 0..255 otherwise", (a) => {
        const lut = new Uint8Array(256), id = Array.from({ length: 256 }, (_, i) => i);
        I.equalizeHistLut(lut, new Uint32Array(256));
        a.expect(Array.from(lut)).toEqual(id);
        const one = new Uint32Array(256); one[77] = 5;
        I.equalizeHistLut(lut, one);
        a.expect(Array.from(lut)).toEqual(id);
        const two = new Uint32Array(256); two[10] = 3; two[20] = 4;
        I.equalizeHistLut(lut, two);
        a.expect(lut[10]).toBe(0);
        a.expect(lut[20]).toBe(255);
        a.expect(lut[5]).toBe(0);
    });
    t.it("is monotone", (a) => {
        const lut = new Uint8Array(256);
        I.equalizeHistLut(lut, histOf(bytes(5000)));
        for (let i = 1; i < 256; i++) a.expect(lut[i] >= lut[i - 1]).toBe(true);
    });
    t.it("rejects wrong sizes and types and hostile arguments", (a) => {
        a.expect(() => I.equalizeHistLut(new Uint8Array(255), new Uint32Array(256))).toThrow(RangeError);
        a.expect(() => I.equalizeHistLut(new Uint8Array(256), new Uint32Array(255))).toThrow(RangeError);
        a.expect(() => I.equalizeHistLut(new Uint8Array(256), new Int32Array(256))).toThrow(TypeError);
        a.expect(() => I.equalizeHistLut(new Float32Array(256), new Uint32Array(256))).toThrow(TypeError);
        a.expect(() => I.equalizeHistLut(new Uint8Array(256))).toThrow(TypeError);
        verify.hostileArgs(a, (v) => I.equalizeHistLut(new Uint8Array(256), v));
    });
});

m.fn("clahe", (t) => {
    t.it("matches a scalar model over shapes, tile grids and clip limits", async (a) => {
        for (const [w, h, tc, tr] of [[8, 8, 1, 1], [16, 12, 2, 2], [20, 20, 4, 5], [33, 17, 3, 2], [9, 9, 9, 9], [40, 30, 8, 8]])
            for (const clip of [1, 2.5, 40]) {
                const src = bytes(w * h), o = new Uint8Array(w * h);
                a.expect(await I.clahe(o, src, w, h, tc, tr, clip)).toBe(o);
                const want = refClahe(src, w, h, tc, tr, clip);
                for (let i = 0; i < o.length; i++) a.expect(Math.abs(o[i] - want[i]) <= 1).toBe(true);
            }
    });
    t.it("computes clip limit from each tile's actual binned pixel count when tiles divide unevenly", async (a) => {
        for (const [w, h, tc, tr, clip] of [[10, 10, 3, 3, 32], [11, 7, 3, 2, 32], [13, 13, 3, 3, 40]]) {
            const src = new Uint8Array(w * h);
            for (let i = 0; i < src.length; i++) src[i] = i % 3 === 0 ? 10 : 20;
            const o = new Uint8Array(w * h);
            await I.clahe(o, src, w, h, tc, tr, clip);
            const want = refClahe(src, w, h, tc, tr, clip);
            a.expect(Array.from(o)).toEqual(Array.from(want));
        }
    });
    t.it("raises the contrast of a low-contrast image", async (a) => {
        const w = 32, h = 32, src = new Uint8Array(w * h);
        for (let i = 0; i < src.length; i++) src[i] = 100 + ((rnd() * 20) | 0);
        const o = new Uint8Array(w * h);
        await I.clahe(o, src, w, h, 4, 4, 8);
        const spread = (arr) => Math.max(...arr) - Math.min(...arr);
        a.expect(spread(o) > spread(src)).toBe(true);
    });
    t.it("rejects wrong tiles, clip, sizes, types, overlap and hostile arguments", async (a) => {
        const o = new Uint8Array(64), s = new Uint8Array(64);
        await a.rejects(I.clahe(o, s, 8, 8, 0, 2, 2), RangeError);
        await a.rejects(I.clahe(o, s, 8, 8, 65, 2, 2), RangeError);
        await a.rejects(I.clahe(o, s, 8, 8, 9, 1, 2), RangeError);
        await a.rejects(I.clahe(o, s, 8, 8, 2, 2, 0.5), RangeError);
        await a.rejects(I.clahe(o, s, 8, 8, 2, 2, NaN));
        await a.rejects(I.clahe(o, s, 7, 8, 2, 2, 2), RangeError);
        await a.rejects(I.clahe(o, new Float32Array(64), 8, 8, 2, 2, 2), TypeError);
        await a.rejects(I.clahe(o, new Uint8Array(o.buffer), 8, 8, 2, 2, 2), RangeError);
        await a.rejects(I.clahe(o, s, 8, 8, 2, 2), TypeError);
        verify.hostileArgs(a, (v) => swallow(I.clahe(new Uint8Array(64), v, 8, 8, 2, 2, 2)));
    });
});

await m.run();

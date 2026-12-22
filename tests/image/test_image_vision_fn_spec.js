// covers: contract dyna:image.* -- otsuThreshold and sobelMagnitude against scalar reference models
import { describeModule, verify } from "dyna:test";
import * as S from "dyna:image";

const m = describeModule("dyna:image");
const swallow = (p) => { if (p && typeof p.catch === "function") p.catch(() => {}); return p; };

let seed = 0x1badf00d;
function rnd() {
    seed ^= seed << 13; seed >>>= 0;
    seed ^= seed >>> 17;
    seed ^= seed << 5; seed >>>= 0;
    return seed / 4294967296;
}
const bytes = (n) => { const a = new Uint8Array(n); for (let i = 0; i < n; i++) a[i] = (rnd() * 256) | 0; return a; };
const floats = (n, lo = -4, hi = 4) => { const a = new Float32Array(n); for (let i = 0; i < n; i++) a[i] = lo + rnd() * (hi - lo); return a; };
const clamp = (v, n) => (v < 0 ? 0 : v >= n ? n - 1 : v);
const close = (got, want, rtol = 2e-5, atol = 2e-5) => got.length === want.length && got.every((g, i) => Math.abs(g - want[i]) <= atol + rtol * Math.abs(want[i]));
const histOf = (src) => { const h = new Uint32Array(256); for (const v of src) h[v]++; return h; };
function refOtsu(hist) {
    let total = 0, sumAll = 0;
    for (let i = 0; i < 256; i++) { total += hist[i]; sumAll += i * hist[i]; }
    if (total === 0) return 0;
    let wB = 0, sumB = 0, best = -1, t = 0;
    for (let i = 0; i < 256; i++) {
        wB += hist[i];
        if (wB === 0) continue;
        const wF = total - wB;
        if (wF === 0) break;
        sumB += i * hist[i];
        const mB = sumB / wB, mF = (sumAll - sumB) / wF, between = wB * wF * (mB - mF) * (mB - mF);
        if (between > best) { best = between; t = i; }
    }
    return t;
}

m.fn("otsuThreshold", (t) => {
    t.it("finds the split of a bimodal histogram and agrees with a scalar model on random ones", (a) => {
        const bi = new Uint32Array(256); bi[50] = 100; bi[200] = 100;
        a.expect(S.otsuThreshold(bi)).toBe(50);
        const blurred = new Uint32Array(256);
        for (let i = 0; i < 256; i++) blurred[i] = Math.round(1000 * (Math.exp(-((i - 60) ** 2) / 200) + Math.exp(-((i - 190) ** 2) / 200)));
        const th = S.otsuThreshold(blurred);
        a.expect(th > 60 && th < 190).toBe(true);
        for (let k = 0; k < 40; k++) { const h = histOf(bytes(1 + ((rnd() * 5000) | 0))); a.expect(S.otsuThreshold(h)).toBe(refOtsu(h)); }
    });
    t.it("answers 0 for an empty or single-bin histogram", (a) => {
        a.expect(S.otsuThreshold(new Uint32Array(256))).toBe(0);
        const one = new Uint32Array(256); one[100] = 9;
        a.expect(S.otsuThreshold(one)).toBe(0);
    });
    t.it("rejects a wrong histogram, type and hostile arguments", (a) => {
        a.expect(() => S.otsuThreshold(new Uint32Array(10))).toThrow(RangeError);
        a.expect(() => S.otsuThreshold(new Float32Array(256))).toThrow(TypeError);
        a.expect(() => S.otsuThreshold()).toThrow(TypeError);
        verify.hostileArgs(a, (v) => S.otsuThreshold(v));
    });
});

m.fn("sobelMagnitude", (t) => {
    const ref = (src, w, h) => {
        const out = new Float64Array(w * h), px = (x, y) => src[clamp(y, h) * w + clamp(x, w)];
        for (let y = 0; y < h; y++)
            for (let x = 0; x < w; x++) {
                const gx = px(x + 1, y - 1) - px(x - 1, y - 1) + 2 * (px(x + 1, y) - px(x - 1, y)) + px(x + 1, y + 1) - px(x - 1, y + 1);
                const gy = px(x - 1, y + 1) + 2 * px(x, y + 1) + px(x + 1, y + 1) - px(x - 1, y - 1) - 2 * px(x, y - 1) - px(x + 1, y - 1);
                out[y * w + x] = Math.hypot(gx, gy);
            }
        return out;
    };
    t.it("matches a scalar model over awkward shapes for u8 and f32", async (a) => {
        for (const [w, h] of [[1, 1], [1, 5], [5, 1], [2, 2], [3, 3], [16, 9], [31, 17], [100, 4]]) {
            for (const src of [bytes(w * h), floats(w * h)]) {
                const o = new Float32Array(w * h);
                await S.sobelMagnitude(o, src, w, h);
                a.expect(close(o, ref(src, w, h), 3e-5, 3e-4)).toBe(true);
            }
        }
    });
    t.it("is zero on a flat image and 4*step on a vertical step edge", async (a) => {
        const flat = new Float32Array(25);
        await S.sobelMagnitude(flat, new Uint8Array(25).fill(9), 5, 5);
        a.expect(flat.every((v) => v === 0)).toBe(true);
        const img = new Uint8Array(25);
        for (let y = 0; y < 5; y++) for (let x = 3; x < 5; x++) img[y * 5 + x] = 10;
        const o = new Float32Array(25);
        await S.sobelMagnitude(o, img, 5, 5);
        a.expect(o[2 * 5 + 2]).toBe(40);
        a.expect(o[2 * 5 + 0]).toBe(0);
    });
    t.it("rejects wrong sizes, types, overlap and hostile arguments", async (a) => {
        await a.rejects(S.sobelMagnitude(new Float32Array(5), new Uint8Array(6), 2, 3), RangeError);
        await a.rejects(S.sobelMagnitude(new Float64Array(6), new Uint8Array(6), 2, 3), TypeError);
        await a.rejects(S.sobelMagnitude(new Float32Array(6), new Uint8Array(6), 2.5, 3));
        const buf = new Float32Array(6);
        await a.rejects(S.sobelMagnitude(buf, new Float32Array(buf.buffer), 2, 3), RangeError);
        verify.hostileArgs(a, (v) => swallow(S.sobelMagnitude(new Float32Array(6), v, 2, 3)));
    });
});

await m.run();

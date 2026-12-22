// covers: contract dyna:image.* -- mse, psnr, ssim against scalar models
import { describeModule, verify } from "dyna:test";
import * as I from "dyna:image";

const m = describeModule("dyna:image");
const swallow = (p) => { if (p && typeof p.catch === "function") p.catch(() => {}); return p; };

let seed = 0x1f83d9ab;
function rnd() {
    seed ^= seed << 13; seed >>>= 0;
    seed ^= seed >>> 17;
    seed ^= seed << 5; seed >>>= 0;
    return seed / 4294967296;
}
const bytes = (n) => { const a = new Uint8Array(n); for (let i = 0; i < n; i++) a[i] = (rnd() * 256) | 0; return a; };
const floats = (n) => { const a = new Float32Array(n); for (let i = 0; i < n; i++) a[i] = rnd() * 2 - 1; return a; };
const SIZES = [1, 2, 7, 8, 9, 63, 4095, 4096, 4097, 70000];

const refMse = (a, b) => { let s = 0; for (let i = 0; i < a.length; i++) s += (a[i] - b[i]) ** 2; return s / a.length; };

function refSsim(a, b, w, h, win) {
    const c1 = (0.01 * 255) ** 2, c2 = (0.03 * 255) ** 2, nn = win * win;
    let total = 0, count = 0;
    for (let y = 0; y + win <= h; y++)
        for (let x = 0; x + win <= w; x++) {
            let sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
            for (let j = 0; j < win; j++) for (let i = 0; i < win; i++) { const va = a[(y + j) * w + x + i], vb = b[(y + j) * w + x + i]; sa += va; sb += vb; saa += va * va; sbb += vb * vb; sab += va * vb; }
            const mua = sa / nn, mub = sb / nn, va = saa / nn - mua * mua, vb = sbb / nn - mub * mub, cov = sab / nn - mua * mub;
            total += ((2 * mua * mub + c1) * (2 * cov + c2)) / ((mua * mua + mub * mub + c1) * (va + vb + c2));
            count++;
        }
    return total / count;
}

m.fn("mse", (t) => {
    t.it("matches a scalar model over awkward sizes for u8 (exact) and f32", async (a) => {
        for (const n of SIZES) {
            const x = bytes(n), y = bytes(n);
            a.expect(await I.mse(x, y)).toBe(refMse(x, y));
            const f = floats(n), g = floats(n);
            a.expect(Math.abs((await I.mse(f, g)) - refMse(f, g)) < 1e-9 * Math.max(1, refMse(f, g))).toBe(true);
        }
    });
    t.it("is 0 for equal arrays and exact at the extremes", async (a) => {
        const z = new Uint8Array(70000), f = new Uint8Array(70000).fill(255);
        a.expect(await I.mse(z, z)).toBe(0);
        a.expect(await I.mse(z, f)).toBe(65025);
    });
    t.it("rejects empty, mixed or mismatched arrays, wrong types and hostile arguments", async (a) => {
        await a.rejects(I.mse(new Uint8Array(0), new Uint8Array(0)), RangeError);
        await a.rejects(I.mse(new Uint8Array(3), new Uint8Array(4)), RangeError);
        await a.rejects(I.mse(new Uint8Array(4), new Float32Array(4)), TypeError);
        await a.rejects(I.mse(new Float64Array(4), new Float64Array(4)), TypeError);
        await a.rejects(I.mse(new Uint8Array(4)), TypeError);
        verify.hostileArgs(a, (v) => swallow(I.mse(v, new Uint8Array(4))));
    });
});

m.fn("psnr", (t) => {
    t.it("is 10 log10(max^2 / mse), Infinity for equal inputs, and honours maxValue", async (a) => {
        const x = bytes(1000), y = bytes(1000), mse = refMse(x, y);
        a.expect(Math.abs((await I.psnr(x, y)) - 10 * Math.log10((255 * 255) / mse)) < 1e-9).toBe(true);
        a.expect(Math.abs((await I.psnr(x, y, 1)) - 10 * Math.log10(1 / mse)) < 1e-9).toBe(true);
        a.expect(await I.psnr(x, x)).toBe(Infinity);
        const f = floats(500), g = floats(500);
        a.expect(Math.abs((await I.psnr(f, g, 2)) - 10 * Math.log10(4 / refMse(f, g))) < 1e-9).toBe(true);
    });
    t.it("rejects a bad maxValue, empty or mismatched arrays, types and hostile arguments", async (a) => {
        const x = new Uint8Array(4);
        await a.rejects(I.psnr(x, x, 0), RangeError);
        await a.rejects(I.psnr(x, x, -5), RangeError);
        await a.rejects(I.psnr(x, x, NaN));
        await a.rejects(I.psnr(new Uint8Array(0), new Uint8Array(0)), RangeError);
        await a.rejects(I.psnr(x, new Uint8Array(5)), RangeError);
        await a.rejects(I.psnr(x, new Float32Array(4)), TypeError);
        verify.hostileArgs(a, (v) => swallow(I.psnr(v, x)));
    });
});

m.fn("ssim", (t) => {
    t.it("matches a scalar model over shapes and windows", async (a) => {
        for (const [w, h, win] of [[3, 3, 3], [7, 7, 7], [8, 9, 5], [20, 13, 7], [31, 31, 11], [16, 40, 3]]) {
            const x = bytes(w * h), y = bytes(w * h);
            a.expect(Math.abs((await I.ssim(x, y, w, h, win)) - refSsim(x, y, w, h, win)) < 1e-9).toBe(true);
        }
    });
    t.it("is exactly 1 for identical images, defaults to a 7x7 window, and drops with noise", async (a) => {
        const w = 24, h = 24, x = bytes(w * h);
        a.expect(await I.ssim(x, x, w, h)).toBe(1);
        const y = Uint8Array.from(x, (v) => Math.min(255, v + ((rnd() * 80) | 0)));
        const s = await I.ssim(x, y, w, h);
        a.expect(s < 1).toBe(true);
        a.expect(Math.abs(s - refSsim(x, y, w, h, 7)) < 1e-9).toBe(true);
    });
    t.it("is symmetric", async (a) => {
        const w = 16, h = 16, x = bytes(w * h), y = bytes(w * h);
        a.expect(await I.ssim(x, y, w, h, 5)).toBe(await I.ssim(y, x, w, h, 5));
    });
    t.it("rejects an even or tiny window, an image smaller than the window, sizes, types and hostile arguments", async (a) => {
        const x = new Uint8Array(64);
        await a.rejects(I.ssim(x, x, 8, 8, 4), RangeError);
        await a.rejects(I.ssim(x, x, 8, 8, 1), RangeError);
        await a.rejects(I.ssim(x, x, 8, 8, 65), RangeError);
        await a.rejects(I.ssim(new Uint8Array(25), new Uint8Array(25), 5, 5, 7), RangeError);
        await a.rejects(I.ssim(x, new Uint8Array(63), 8, 8), RangeError);
        await a.rejects(I.ssim(x, new Float32Array(64), 8, 8), TypeError);
        await a.rejects(I.ssim(x, x, 8), TypeError);
        await a.rejects(I.ssim(x, x, 0, 8));
        verify.hostileArgs(a, (v) => swallow(I.ssim(v, x, 8, 8)));
    });
});

await m.run();

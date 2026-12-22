// covers: contract dyna:image.* -- rgbToHsv, hsvToRgb, rgbToYCbCr, yCbCrToRgb against scalar models
import { describeModule, verify } from "dyna:test";
import * as I from "dyna:image";

const m = describeModule("dyna:image");
const swallow = (p) => { if (p && typeof p.catch === "function") p.catch(() => {}); return p; };

let seed = 0xcbbb9d5d;
function rnd() {
    seed ^= seed << 13; seed >>>= 0;
    seed ^= seed >>> 17;
    seed ^= seed << 5; seed >>>= 0;
    return seed / 4294967296;
}
const bytes = (n) => { const a = new Uint8Array(n); for (let i = 0; i < n; i++) a[i] = (rnd() * 256) | 0; return a; };
const sat = (v) => (v < 0 ? 0 : v > 255 ? 255 : v);
const PIXELS = [1, 2, 7, 64, 1000];

function refHsv(r, g, b) {
    const mx = Math.max(r, g, b), mn = Math.min(r, g, b), d = mx - mn;
    let h = 0;
    if (d !== 0) {
        if (mx === r) h = (((g - b) / d) % 6) * 60;
        else if (mx === g) h = ((b - r) / d + 2) * 60;
        else h = ((r - g) / d + 4) * 60;
        if (h < 0) h += 360;
    }
    return [Math.fround(h), Math.fround(mx === 0 ? 0 : d / mx), Math.fround(mx / 255)];
}

function refRgb(h, s, v) {
    s = Math.min(1, Math.max(0, s)); v = Math.min(1, Math.max(0, v));
    h = h % 360; if (h < 0) h += 360;
    h /= 60;
    const sector = Math.floor(h), c = v * s, x = c * (1 - Math.abs((h % 2) - 1)), mm = v - c;
    const [r, g, b] = [[c, x, 0], [x, c, 0], [0, c, x], [0, x, c], [x, 0, c], [c, 0, x]][Math.min(sector, 5)];
    return [r, g, b].map((q) => sat(Math.floor((q + mm) * 255 + 0.5)));
}

m.fn("rgbToHsv", (t) => {
    t.it("matches a scalar model over random pixels and the named colors", async (a) => {
        for (const n of PIXELS) {
            const rgb = bytes(3 * n), o = new Float32Array(3 * n);
            a.expect(await I.rgbToHsv(o, rgb)).toBe(o);
            for (let i = 0; i < n; i++) {
                const want = refHsv(rgb[3 * i], rgb[3 * i + 1], rgb[3 * i + 2]);
                for (let k = 0; k < 3; k++) a.expect(Math.abs(o[3 * i + k] - want[k]) < 1e-4).toBe(true);
            }
        }
        const named = Uint8Array.from([255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 128, 128, 128]), o = new Float32Array(18);
        await I.rgbToHsv(o, named);
        a.expect(Array.from(o.subarray(0, 3))).toEqual([0, 1, 1]);
        a.expect(Array.from(o.subarray(3, 6))).toEqual([120, 1, 1]);
        a.expect(Array.from(o.subarray(6, 9))).toEqual([240, 1, 1]);
        a.expect(Array.from(o.subarray(9, 12))).toEqual([0, 0, 0]);
        a.expect(Array.from(o.subarray(12, 15))).toEqual([0, 0, 1]);
    });
    t.it("rejects lengths that differ or are not a multiple of 3, types, overlap and hostile arguments", async (a) => {
        await a.rejects(I.rgbToHsv(new Float32Array(6), new Uint8Array(3)), RangeError);
        await a.rejects(I.rgbToHsv(new Float32Array(4), new Uint8Array(4)), RangeError);
        await a.rejects(I.rgbToHsv(new Uint8Array(3), new Uint8Array(3)), TypeError);
        await a.rejects(I.rgbToHsv(new Float32Array(3), new Float32Array(3)), TypeError);
        await a.rejects(I.rgbToHsv(new Float32Array(3)), TypeError);
        const o = new Float32Array(3);
        await a.rejects(I.rgbToHsv(o, new Uint8Array(o.buffer, 0, 3)), RangeError);
        verify.hostileArgs(a, (v) => swallow(I.rgbToHsv(new Float32Array(3), v)));
    });
});

m.fn("hsvToRgb", (t) => {
    t.it("matches a scalar model over random and out-of-range values", async (a) => {
        for (const n of PIXELS) {
            const hsv = new Float32Array(3 * n), o = new Uint8Array(3 * n);
            for (let i = 0; i < n; i++) { hsv[3 * i] = rnd() * 900 - 270; hsv[3 * i + 1] = rnd() * 1.4 - 0.2; hsv[3 * i + 2] = rnd() * 1.4 - 0.2; }
            a.expect(await I.hsvToRgb(o, hsv)).toBe(o);
            for (let i = 0; i < n; i++) a.expect(Array.from(o.subarray(3 * i, 3 * i + 3))).toEqual(refRgb(hsv[3 * i], hsv[3 * i + 1], hsv[3 * i + 2]));
        }
    });
    t.it("round-trips rgb through hsv within one level", async (a) => {
        const rgb = bytes(3 * 2000), hsv = new Float32Array(3 * 2000), back = new Uint8Array(3 * 2000);
        await I.rgbToHsv(hsv, rgb);
        await I.hsvToRgb(back, hsv);
        for (let i = 0; i < rgb.length; i++) a.expect(Math.abs(rgb[i] - back[i]) <= 1).toBe(true);
    });
    t.it("a non-finite component leaves out untouched", async (a) => {
        const o = new Uint8Array(6).fill(9);
        await a.rejects(I.hsvToRgb(o, new Float32Array([0, 1, 1, NaN, 1, 1])), RangeError);
        a.expect(Array.from(o)).toEqual([9, 9, 9, 9, 9, 9]);
        await a.rejects(I.hsvToRgb(o, new Float32Array([0, 1, 1, 0, 1, Infinity])), RangeError);
        a.expect(Array.from(o)).toEqual([9, 9, 9, 9, 9, 9]);
    });
    t.it("rejects non-finite components, lengths, types, overlap and hostile arguments", async (a) => {
        await a.rejects(I.hsvToRgb(new Uint8Array(3), new Float32Array([NaN, 0, 0])), RangeError);
        await a.rejects(I.hsvToRgb(new Uint8Array(3), new Float32Array([0, Infinity, 0])), RangeError);
        await a.rejects(I.hsvToRgb(new Uint8Array(6), new Float32Array(3)), RangeError);
        await a.rejects(I.hsvToRgb(new Float32Array(3), new Float32Array(3)), TypeError);
        await a.rejects(I.hsvToRgb(new Uint8Array(3), new Uint8Array(3)), TypeError);
        const h = new Float32Array(3);
        await a.rejects(I.hsvToRgb(new Uint8Array(h.buffer, 0, 3), h), RangeError);
        verify.hostileArgs(a, (v) => swallow(I.hsvToRgb(new Uint8Array(3), v)));
    });
});

m.fn("rgbToYCbCr", (t) => {
    t.it("matches the fixed-point model exactly over random pixels", async (a) => {
        for (const n of PIXELS) {
            const rgb = bytes(3 * n), o = new Uint8Array(3 * n);
            a.expect(await I.rgbToYCbCr(o, rgb)).toBe(o);
            for (let i = 0; i < n; i++) {
                const r = rgb[3 * i], g = rgb[3 * i + 1], b = rgb[3 * i + 2];
                a.expect(Array.from(o.subarray(3 * i, 3 * i + 3))).toEqual([sat((77 * r + 150 * g + 29 * b + 128) >> 8), sat(128 + ((-43 * r - 85 * g + 128 * b + 128) >> 8)), sat(128 + ((128 * r - 107 * g - 21 * b + 128) >> 8))]);
            }
        }
    });
    t.it("maps gray to neutral chroma, black and white to the range ends", async (a) => {
        const o = new Uint8Array(9);
        await I.rgbToYCbCr(o, Uint8Array.from([0, 0, 0, 255, 255, 255, 100, 100, 100]));
        a.expect(Array.from(o)).toEqual([0, 128, 128, 255, 128, 128, 100, 128, 128]);
    });
    t.it("rejects lengths, types, overlap and hostile arguments", async (a) => {
        await a.rejects(I.rgbToYCbCr(new Uint8Array(6), new Uint8Array(3)), RangeError);
        await a.rejects(I.rgbToYCbCr(new Uint8Array(4), new Uint8Array(4)), RangeError);
        await a.rejects(I.rgbToYCbCr(new Float32Array(3), new Uint8Array(3)), TypeError);
        const s = new Uint8Array(6);
        await a.rejects(I.rgbToYCbCr(s.subarray(0, 3), s), RangeError);
        await a.rejects(I.rgbToYCbCr(new Uint8Array(3)), TypeError);
        verify.hostileArgs(a, (v) => swallow(I.rgbToYCbCr(new Uint8Array(3), v)));
    });
});

m.fn("yCbCrToRgb", (t) => {
    t.it("matches the fixed-point model exactly over random pixels", async (a) => {
        for (const n of PIXELS) {
            const ycc = bytes(3 * n), o = new Uint8Array(3 * n);
            a.expect(await I.yCbCrToRgb(o, ycc)).toBe(o);
            for (let i = 0; i < n; i++) {
                const y = ycc[3 * i], cb = ycc[3 * i + 1] - 128, cr = ycc[3 * i + 2] - 128;
                a.expect(Array.from(o.subarray(3 * i, 3 * i + 3))).toEqual([sat(y + ((359 * cr + 128) >> 8)), sat(y - ((88 * cb + 183 * cr + 128) >> 8)), sat(y + ((454 * cb + 128) >> 8))]);
            }
        }
    });
    t.it("round-trips rgb through YCbCr within a few levels", async (a) => {
        const rgb = bytes(3 * 3000), ycc = new Uint8Array(3 * 3000), back = new Uint8Array(3 * 3000);
        await I.rgbToYCbCr(ycc, rgb);
        await I.yCbCrToRgb(back, ycc);
        for (let i = 0; i < rgb.length; i++) a.expect(Math.abs(rgb[i] - back[i]) <= 4).toBe(true);
    });
    t.it("rejects lengths, types, overlap and hostile arguments", async (a) => {
        await a.rejects(I.yCbCrToRgb(new Uint8Array(6), new Uint8Array(3)), RangeError);
        await a.rejects(I.yCbCrToRgb(new Uint8Array(5), new Uint8Array(5)), RangeError);
        await a.rejects(I.yCbCrToRgb(new Uint8Array(3), new Float32Array(3)), TypeError);
        const s = new Uint8Array(6);
        await a.rejects(I.yCbCrToRgb(s.subarray(3), s), RangeError);
        await a.rejects(I.yCbCrToRgb(new Uint8Array(3)), TypeError);
        verify.hostileArgs(a, (v) => swallow(I.yCbCrToRgb(new Uint8Array(3), v)));
    });
});

await m.run();

// covers: contract dyna:simd.* -- byte distances, summed-area tables and 2-D convolution against scalar reference models
import { describeModule, verify } from "dyna:test";
import * as S from "dyna:simd";

const m = describeModule("dyna:simd");

let seed = 0x2545f491;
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
const SIZES = [0, 1, 2, 7, 8, 9, 15, 16, 17, 63, 64, 65, 255, 256, 257, 4095, 4096, 4097, 65535, 65536, 65537, 140000];

function refDist(kind, a, b) {
    let r = 0;
    for (let i = 0; i < a.length; i++) {
        const d = a[i] - b[i];
        if (kind === "sad") r += Math.abs(d);
        else if (kind === "ssd") r += d * d;
        else { let x = a[i] ^ b[i]; while (x) { r += x & 1; x >>= 1; } }
    }
    return r;
}

function refConv3(src, w, h, k) {
    const out = new Float64Array(w * h);
    for (let y = 0; y < h; y++)
        for (let x = 0; x < w; x++) {
            let acc = 0;
            for (let j = -1; j <= 1; j++)
                for (let i = -1; i <= 1; i++) acc += k[(j + 1) * 3 + (i + 1)] * src[clamp(y + j, h) * w + clamp(x + i, w)];
            out[y * w + x] = acc;
        }
    return out;
}

function refSep(src, w, h, kx, ky) {
    const tmp = new Float64Array(w * h), out = new Float64Array(w * h);
    const rx = (kx.length - 1) / 2, ry = (ky.length - 1) / 2;
    for (let y = 0; y < h; y++)
        for (let x = 0; x < w; x++) {
            let acc = 0;
            for (let i = 0; i < kx.length; i++) acc += kx[i] * src[y * w + clamp(x + i - rx, w)];
            tmp[y * w + x] = acc;
        }
    for (let y = 0; y < h; y++)
        for (let x = 0; x < w; x++) {
            let acc = 0;
            for (let j = 0; j < ky.length; j++) acc += ky[j] * tmp[clamp(y + j - ry, h) * w + x];
            out[y * w + x] = acc;
        }
    return out;
}

const dist = [["u8Sad", "sad"], ["u8Ssd", "ssd"], ["u8Hamming", "hamming"]];
for (const [name, kind] of dist) {
    m.fn(name, (t) => {
        t.it("matches a scalar model over every size around the vector, block and word edges", (a) => {
            for (const n of SIZES) {
                const x = bytes(n), y = bytes(n);
                a.expect(S[name](x, y)).toBe(refDist(kind, x, y));
            }
        });
        t.it("is exact at the extremes and zero for equal inputs", (a) => {
            const n = 70000;
            const lo = new Uint8Array(n), hi = new Uint8Array(n).fill(255);
            a.expect(S[name](lo, lo)).toBe(0);
            a.expect(S[name](hi, hi)).toBe(0);
            a.expect(S[name](lo, hi)).toBe(kind === "sad" ? 255 * n : kind === "ssd" ? 65025 * n : 8 * n);
        });
        t.it("takes an (offset, length) window over both arrays and checks its edges", (a) => {
            const x = bytes(300), y = bytes(300);
            a.expect(S[name](x, y, 37, 100)).toBe(refDist(kind, x.subarray(37, 137), y.subarray(37, 137)));
            a.expect(S[name](x, y, 0, 0)).toBe(0);
            a.expect(S[name](x, y, 300, 0)).toBe(0);
            a.expect(S[name](x, y, 0, 300)).toBe(refDist(kind, x, y));
            a.expect(() => S[name](x, y, 1, 300)).toThrow(RangeError);
            a.expect(() => S[name](x, y, 301, 0)).toThrow(RangeError);
            a.expect(() => S[name](x, y, -1, 1)).toThrow(RangeError);
            a.expect(() => S[name](x, y, 0, 1.5)).toThrow(TypeError);
            a.expect(() => S[name](x, y, 0)).toThrow(TypeError);
            a.expect(() => S[name](x, y, 0, 1, 2)).toThrow(TypeError);
        });
        t.it("works on views with a byte offset and on Uint8ClampedArray", (a) => {
            const buf = new Uint8Array(64).map((_, i) => i * 3);
            const x = new Uint8Array(buf.buffer, 5, 40), y = new Uint8ClampedArray(buf.buffer, 9, 40);
            a.expect(S[name](x, y)).toBe(refDist(kind, x, y));
        });
        t.it("rejects other types, mismatched lengths, detached buffers and hostile arguments", (a) => {
            a.expect(() => S[name](new Uint8Array(4), new Uint8Array(5))).toThrow(RangeError);
            a.expect(() => S[name](new Int8Array(4), new Uint8Array(4))).toThrow(TypeError);
            a.expect(() => S[name](new Uint8Array(4), new Float32Array(1))).toThrow(TypeError);
            a.expect(() => S[name]([1, 2], [1, 2])).toThrow(TypeError);
            a.expect(() => S[name](new DataView(new ArrayBuffer(4)), new Uint8Array(4))).toThrow(TypeError);
            a.expect(() => S[name](new Uint8Array(4))).toThrow(TypeError);
            const d = new Uint8Array(8);
            structuredClone(d.buffer, { transfer: [d.buffer] });
            a.expect(() => S[name](d, new Uint8Array(8))).toThrow(TypeError);
            verify.hostileArgs(a, (v) => S[name](v, new Uint8Array(4)));
            let calls = 0;
            const evil = { valueOf() { calls++; throw new Error("boom"); } };
            a.expect(() => S[name](new Uint8Array(4), new Uint8Array(4), evil, 1)).toThrow(Error);
            a.expect(calls).toBe(1);
        });
    });
}

m.fn("summedArea2D", (t) => {
    const make = (src, w, h) => { const o = new Float64Array((w + 1) * (h + 1)); S.summedArea2D(o, src, w, h); return o; };
    t.it("holds the running 2-D sums with a zero first row and column, for u8, f32 and f64", (a) => {
        for (const [w, h] of [[1, 1], [1, 9], [9, 1], [7, 5], [16, 16], [33, 17], [257, 3]]) {
            for (const src of [bytes(w * h), floats(w * h), Float64Array.from(floats(w * h))]) {
                const o = make(src, w, h);
                for (let x = 0; x <= w; x++) a.expect(o[x]).toBe(0);
                for (let y = 0; y <= h; y++) a.expect(o[y * (w + 1)]).toBe(0);
                let want = new Float64Array((w + 1) * (h + 1));
                for (let y = 0; y < h; y++)
                    for (let x = 0; x < w; x++) want[(y + 1) * (w + 1) + x + 1] = src[y * w + x] + want[y * (w + 1) + x + 1] + want[(y + 1) * (w + 1) + x] - want[y * (w + 1) + x];
                a.expect(close(o, want, 1e-12, 1e-6)).toBe(true);
            }
        }
    });
    t.it("answers any box sum from four corners exactly for u8", (a) => {
        const w = 40, h = 30, src = bytes(w * h), o = make(src, w, h);
        for (let q = 0; q < 50; q++) {
            const x0 = (rnd() * w) | 0, y0 = (rnd() * h) | 0, x1 = x0 + 1 + ((rnd() * (w - x0)) | 0), y1 = y0 + 1 + ((rnd() * (h - y0)) | 0);
            let want = 0;
            for (let y = y0; y < y1; y++) for (let x = x0; x < x1; x++) want += src[y * w + x];
            a.expect(o[y1 * (w + 1) + x1] - o[y0 * (w + 1) + x1] - o[y1 * (w + 1) + x0] + o[y0 * (w + 1) + x0]).toBe(want);
        }
    });
    t.it("propagates NaN and returns out", (a) => {
        const src = new Float32Array([1, NaN, 3, 4]), o = new Float64Array(9);
        a.expect(S.summedArea2D(o, src, 2, 2)).toBe(o);
        a.expect(Number.isNaN(o[5])).toBe(true);
        a.expect(o[1]).toBe(0);
    });
    t.it("rejects wrong sizes, types, overlap, bad dimensions and hostile arguments", (a) => {
        const o = new Float64Array(12), s = new Uint8Array(6);
        a.expect(() => S.summedArea2D(o, s, 3, 3)).toThrow(RangeError);
        S.summedArea2D(new Float64Array(12), s, 2, 3);
        a.expect(() => S.summedArea2D(new Float64Array(11), s, 2, 3)).toThrow(RangeError);
        a.expect(() => S.summedArea2D(new Float32Array(12), s, 2, 3)).toThrow(TypeError);
        a.expect(() => S.summedArea2D(o, new Int16Array(6), 2, 3)).toThrow(TypeError);
        for (const bad of [0, -1, 1.5, NaN, Infinity, 2 ** 31, "x"]) a.expect(() => S.summedArea2D(o, s, bad, 3)).toThrow();
        a.expect(() => S.summedArea2D(o, s, 2)).toThrow(TypeError);
        const big = new Float64Array(16);
        a.expect(() => S.summedArea2D(big, new Float64Array(big.buffer, 0, 9), 3, 3)).toThrow(RangeError);
        verify.hostileArgs(a, (v) => S.summedArea2D(v, s, 2, 3));
        let n = 0;
        a.expect(() => S.summedArea2D(o, s, { valueOf() { n++; return 2; } }, { valueOf() { n++; throw new Error("h"); } })).toThrow(Error);
        a.expect(n).toBe(2);
    });
});

m.fn("conv2d3x3", (t) => {
    const run = (src, w, h, k) => { const o = new Float32Array(w * h); S.conv2d3x3(o, src, w, h, k); return o; };
    t.it("matches a scalar model with clamped edges over awkward shapes, for f32 and u8", (a) => {
        for (const [w, h] of [[1, 1], [1, 7], [7, 1], [2, 2], [3, 3], [5, 4], [16, 9], [17, 17], [64, 3], [100, 37]]) {
            const k = floats(9, -2, 2);
            for (const src of [floats(w * h), bytes(w * h)]) a.expect(close(run(src, w, h, k), refConv3(src, w, h, k), 1e-4, 5e-3)).toBe(true);
        }
    });
    t.it("an identity kernel copies, a sum kernel counts the clamped neighbourhood", (a) => {
        const src = bytes(20 * 11), id = new Float32Array([0, 0, 0, 0, 1, 0, 0, 0, 0]);
        a.expect(Array.from(run(src, 20, 11, id))).toEqual(Array.from(src));
        const ones = run(new Uint8Array(20 * 11).fill(1), 20, 11, new Float32Array(9).fill(1));
        a.expect(ones[0]).toBe(9);
        a.expect(ones[5 * 20 + 7]).toBe(9);
    });
    t.it("is a correlation, not a flipped convolution", (a) => {
        const src = new Float32Array([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0]);
        const k = new Float32Array([1, 2, 3, 4, 5, 6, 7, 8, 9]);
        a.expect(run(src, 4, 4, k)[1 * 4 + 1]).toBe(9);
    });
    t.it("rejects wrong shapes, kernels, types, overlap and hostile arguments", (a) => {
        const o = new Float32Array(12), s = new Uint8Array(12), k = new Float32Array(9);
        S.conv2d3x3(o, s, 3, 4, k);
        a.expect(() => S.conv2d3x3(o, s, 4, 4, k)).toThrow(RangeError);
        a.expect(() => S.conv2d3x3(new Float32Array(11), s, 3, 4, k)).toThrow(RangeError);
        a.expect(() => S.conv2d3x3(o, s, 3, 4, new Float32Array(8))).toThrow(RangeError);
        a.expect(() => S.conv2d3x3(o, s, 3, 4, new Float32Array(10))).toThrow(RangeError);
        a.expect(() => S.conv2d3x3(o, s, 3, 4, new Float64Array(9))).toThrow(TypeError);
        a.expect(() => S.conv2d3x3(new Uint8Array(12), s, 3, 4, k)).toThrow(TypeError);
        a.expect(() => S.conv2d3x3(o, new Float64Array(12), 3, 4, k)).toThrow(TypeError);
        a.expect(() => S.conv2d3x3(o, new Float32Array(o.buffer), 3, 4, k)).toThrow(RangeError);
        a.expect(() => S.conv2d3x3(o, s, 3, 4)).toThrow(TypeError);
        for (const bad of [0, -3, 2.5, NaN, Infinity]) a.expect(() => S.conv2d3x3(o, s, bad, 4, k)).toThrow();
        verify.hostileArgs(a, (v) => S.conv2d3x3(o, v, 3, 4, k));
    });
});

m.fn("separableConv2d", (t) => {
    const run = (src, w, h, kx, ky) => { const o = new Float32Array(w * h); S.separableConv2d(o, src, w, h, kx, ky); return o; };
    t.it("matches a scalar row-then-column model for every odd kernel length up to the wide edge", (a) => {
        for (const [w, h] of [[1, 1], [1, 6], [6, 1], [5, 5], [9, 4], [31, 17], [70, 9]]) {
            for (const [nx, ny] of [[1, 1], [3, 3], [5, 1], [1, 7], [7, 5], [63, 3], [3, 63]]) {
                const kx = floats(nx, -1, 1), ky = floats(ny, -1, 1);
                for (const src of [floats(w * h), bytes(w * h)]) a.expect(close(run(src, w, h, kx, ky), refSep(src, w, h, kx, ky), 5e-5, 5e-4)).toBe(true);
            }
        }
    });
    t.it("equals conv2d3x3 for an outer-product kernel", (a) => {
        const w = 23, h = 19, src = floats(w * h), kx = new Float32Array([1, 2, 1]), ky = new Float32Array([1, 0, -1]);
        const full = new Float32Array(9);
        for (let j = 0; j < 3; j++) for (let i = 0; i < 3; i++) full[j * 3 + i] = ky[j] * kx[i];
        const o = new Float32Array(w * h);
        S.conv2d3x3(o, src, w, h, full);
        a.expect(close(run(src, w, h, kx, ky), o, 1e-5, 1e-4)).toBe(true);
    });
    t.it("a one-tap pair scales and the result is returned in out", (a) => {
        const src = bytes(10 * 3), o = new Float32Array(30);
        a.expect(S.separableConv2d(o, src, 10, 3, new Float32Array([2]), new Float32Array([3]))).toBe(o);
        a.expect(Array.from(o)).toEqual(Array.from(src, (v) => v * 6));
    });
    t.it("rejects even, empty and oversized kernels, wrong shapes, types, overlap and hostile arguments", (a) => {
        const o = new Float32Array(12), s = new Uint8Array(12), k3 = new Float32Array(3);
        S.separableConv2d(o, s, 3, 4, k3, k3);
        for (const n of [0, 2, 4, 64, 65]) {
            a.expect(() => S.separableConv2d(o, s, 3, 4, new Float32Array(n), k3)).toThrow(RangeError);
            a.expect(() => S.separableConv2d(o, s, 3, 4, k3, new Float32Array(n))).toThrow(RangeError);
        }
        a.expect(() => S.separableConv2d(o, s, 4, 4, k3, k3)).toThrow(RangeError);
        a.expect(() => S.separableConv2d(o, s, 3, 4, new Float64Array(3), k3)).toThrow(TypeError);
        a.expect(() => S.separableConv2d(new Float32Array(o.buffer, 0, 12), new Float32Array(o.buffer, 0, 12), 3, 4, k3, k3)).toThrow(RangeError);
        a.expect(() => S.separableConv2d(o, s, 3, 4, k3)).toThrow(TypeError);
        verify.hostileArgs(a, (v) => S.separableConv2d(o, v, 3, 4, k3, k3));
    });
});

function refRound(v) { const f = Math.floor(v), d = v - f; return d < 0.5 ? f : d > 0.5 ? f + 1 : (f % 2 === 0 ? f : f + 1); }
const histOf = (src) => { const h = new Uint32Array(256); for (const v of src) h[v]++; return h; };

m.fn("u8ToF32", (t) => {
    t.it("matches a scalar model with default and explicit scale and offset", (a) => {
        for (const n of [0, 1, 7, 8, 9, 63, 64, 65, 1000]) {
            const src = bytes(n), o = new Float32Array(n);
            S.u8ToF32(o, src);
            a.expect(Array.from(o)).toEqual(Array.from(src));
            S.u8ToF32(o, src, 1 / 255, -0.5);
            a.expect(close(o, Float32Array.from(src, (v) => v * Math.fround(1 / 255) - 0.5), 1e-6, 1e-6)).toBe(true);
        }
    });
    t.it("rejects mismatched lengths, non-finite scale, wrong types and hostile arguments", (a) => {
        a.expect(() => S.u8ToF32(new Float32Array(3), new Uint8Array(4))).toThrow(RangeError);
        a.expect(() => S.u8ToF32(new Float32Array(4), new Uint8Array(4), NaN)).toThrow(RangeError);
        a.expect(() => S.u8ToF32(new Float32Array(4), new Uint8Array(4), 1, Infinity)).toThrow(RangeError);
        a.expect(() => S.u8ToF32(new Float32Array(4), new Uint8Array(4), 1e300, 0)).toThrow(RangeError);
        a.expect(() => S.u8ToF32(new Float32Array(4), new Uint8Array(4), -1e300, 0)).toThrow(RangeError);
        a.expect(() => S.u8ToF32(new Float32Array(4), new Uint8Array(4), 1, 1e300)).toThrow(RangeError);
        a.expect(() => S.u8ToF32(new Float32Array(4), new Uint8Array(4), 1, -1e300)).toThrow(RangeError);
        a.expect(() => S.u8ToF32(new Float32Array(4), new Uint8Array(4), 3.4028236e38, 0)).toThrow(RangeError);
        a.expect(() => S.u8ToF32(new Float32Array(4), new Uint8Array(4), -3.4028236e38, 0)).toThrow(RangeError);
        a.expect(() => S.u8ToF32(new Float32Array(4), new Uint8Array(4), 3.4028235e38, 0)).toThrow(RangeError);
        a.expect(() => S.u8ToF32(new Float32Array(4), new Uint8Array(4), 1, 3.4028236e38)).toThrow(RangeError);
        a.expect(() => S.u8ToF32(new Float32Array(4), new Uint8Array(4), 1, -3.4028236e38)).toThrow(RangeError);
        a.expect(() => S.u8ToF32(new Float32Array(4), new Uint8Array(4), 1, 3.4028235e38)).toThrow(RangeError);
        const fmax = 3.4028234663852886e38;
        const okOut = new Float32Array(2);
        S.u8ToF32(okOut, new Uint8Array([0, 1]), fmax, 0);
        a.expect(okOut[0]).toBe(0);
        a.expect(okOut[1]).toBe(fmax);
        S.u8ToF32(okOut, new Uint8Array([0, 1]), -fmax, 0);
        a.expect(okOut[1]).toBe(-fmax);
        S.u8ToF32(okOut, new Uint8Array([0, 0]), 1, fmax);
        a.expect(okOut[0]).toBe(fmax);
        S.u8ToF32(okOut, new Uint8Array([0, 0]), 1, -fmax);
        a.expect(okOut[0]).toBe(-fmax);
        a.expect(() => S.u8ToF32(new Float64Array(4), new Uint8Array(4))).toThrow(TypeError);
        a.expect(() => S.u8ToF32(new Float32Array(4), new Float32Array(4))).toThrow(TypeError);
        a.expect(() => S.u8ToF32(new Float32Array(4))).toThrow(TypeError);
        verify.hostileArgs(a, (v) => S.u8ToF32(new Float32Array(4), v));
    });
});

m.fn("f32ToU8", (t) => {
    t.it("rounds to nearest even, saturates and maps NaN to 0", (a) => {
        const src = new Float32Array([-5, -0.4, 0, 0.5, 1.5, 2.5, 3.49, 254.5, 255, 255.4, 1e9, -1e9, NaN, Infinity, -Infinity]);
        const o = new Uint8Array(src.length);
        S.f32ToU8(o, src);
        a.expect(Array.from(o)).toEqual([0, 0, 0, 0, 2, 2, 3, 254, 255, 255, 255, 0, 0, 255, 0]);
    });
    t.it("applies scale and offset and matches a model over random values", (a) => {
        const src = floats(1000, -1, 2), o = new Uint8Array(1000);
        S.f32ToU8(o, src, 255, 0.25);
        const want = Array.from(src, (v) => { const x = Math.fround(Math.fround(v * 255) + 0.25); return x >= 255 ? 255 : x > 0 ? refRound(x) : 0; });
        a.expect(Array.from(o)).toEqual(want);
    });
    t.it("rejects mismatched lengths, non-finite scale and wrong types", (a) => {
        a.expect(() => S.f32ToU8(new Uint8Array(3), new Float32Array(4))).toThrow(RangeError);
        a.expect(() => S.f32ToU8(new Uint8Array(4), new Float32Array(4), Infinity)).toThrow(RangeError);
        a.expect(() => S.f32ToU8(new Uint8Array(4), new Float32Array(4), 1e300, 0)).toThrow(RangeError);
        a.expect(() => S.f32ToU8(new Uint8Array(4), new Float32Array(4), -1e300, 0)).toThrow(RangeError);
        a.expect(() => S.f32ToU8(new Uint8Array(4), new Float32Array(4), 1, 1e300)).toThrow(RangeError);
        a.expect(() => S.f32ToU8(new Uint8Array(4), new Float32Array(4), 1, -1e300)).toThrow(RangeError);
        a.expect(() => S.f32ToU8(new Uint8Array(4), new Float32Array(4), 3.4028236e38, 0)).toThrow(RangeError);
        a.expect(() => S.f32ToU8(new Uint8Array(4), new Float32Array(4), -3.4028236e38, 0)).toThrow(RangeError);
        a.expect(() => S.f32ToU8(new Uint8Array(4), new Float32Array(4), 3.4028235e38, 0)).toThrow(RangeError);
        a.expect(() => S.f32ToU8(new Uint8Array(4), new Float32Array(4), 1, 3.4028236e38)).toThrow(RangeError);
        a.expect(() => S.f32ToU8(new Uint8Array(4), new Float32Array(4), 1, -3.4028236e38)).toThrow(RangeError);
        a.expect(() => S.f32ToU8(new Uint8Array(4), new Float32Array(4), 1, 3.4028235e38)).toThrow(RangeError);
        const okU8 = new Uint8Array(2);
        S.f32ToU8(okU8, new Float32Array([0, 1]), 3.4028234663852886e38, 0);
        a.expect(okU8[0]).toBe(0);
        a.expect(okU8[1]).toBe(255);
        S.f32ToU8(okU8, new Float32Array([0, 1]), -3.4028234663852886e38, 0);
        a.expect(okU8[1]).toBe(0);
        S.f32ToU8(okU8, new Float32Array([0, 0]), 1, 3.4028234663852886e38);
        a.expect(okU8[0]).toBe(255);
        S.f32ToU8(okU8, new Float32Array([0, 0]), 1, -3.4028234663852886e38);
        a.expect(okU8[0]).toBe(0);
        a.expect(() => S.f32ToU8(new Float32Array(4), new Float32Array(4))).toThrow(TypeError);
        a.expect(() => S.f32ToU8(new Uint8Array(4), new Uint8Array(4))).toThrow(TypeError);
        verify.hostileArgs(a, (v) => S.f32ToU8(new Uint8Array(4), v));
    });
});

m.fn("lutU8", (t) => {
    t.it("maps through the table, also in place", (a) => {
        const lut = bytes(256), src = bytes(1000), o = new Uint8Array(1000);
        S.lutU8(o, src, lut);
        a.expect(Array.from(o)).toEqual(Array.from(src, (v) => lut[v]));
        const copy = Uint8Array.from(src);
        S.lutU8(copy, copy, lut);
        a.expect(Array.from(copy)).toEqual(Array.from(o));
    });
    t.it("rejects a wrong table, mismatched lengths, partial overlap and wrong types", (a) => {
        const lut = new Uint8Array(256), src = new Uint8Array(16);
        a.expect(() => S.lutU8(new Uint8Array(16), src, new Uint8Array(255))).toThrow(RangeError);
        a.expect(() => S.lutU8(new Uint8Array(15), src, lut)).toThrow(RangeError);
        const buf = new Uint8Array(32);
        a.expect(() => S.lutU8(buf.subarray(0, 16), buf.subarray(8, 24), lut)).toThrow(RangeError);
        a.expect(() => S.lutU8(lut.subarray(0, 16), src, lut)).toThrow(RangeError);
        a.expect(() => S.lutU8(new Uint8Array(16), src, new Int8Array(256))).toThrow(TypeError);
        verify.hostileArgs(a, (v) => S.lutU8(new Uint8Array(16), v, lut));
    });
});

m.fn("u8Histogram", (t) => {
    t.it("counts every byte over the awkward sizes and overwrites old contents", (a) => {
        for (const n of SIZES) {
            const src = bytes(n), h = new Uint32Array(256).fill(7);
            S.u8Histogram(h, src);
            a.expect(Array.from(h)).toEqual(Array.from(histOf(src)));
        }
    });
    t.it("takes a window and checks its edges", (a) => {
        const src = bytes(500), h = new Uint32Array(256);
        S.u8Histogram(h, src, 100, 300);
        a.expect(Array.from(h)).toEqual(Array.from(histOf(src.subarray(100, 400))));
        a.expect(S.u8Histogram(h, src, 500, 0)).toBe(h);
        a.expect(h.every((v) => v === 0)).toBe(true);
        a.expect(() => S.u8Histogram(h, src, 1, 500)).toThrow(RangeError);
        a.expect(() => S.u8Histogram(h, src, 0, 1.5)).toThrow(TypeError);
        a.expect(() => S.u8Histogram(h, src, 0)).toThrow(TypeError);
    });
    t.it("rejects a wrong histogram or type and hostile arguments", (a) => {
        a.expect(() => S.u8Histogram(new Uint32Array(255), new Uint8Array(4))).toThrow(RangeError);
        a.expect(() => S.u8Histogram(new Int32Array(256), new Uint8Array(4))).toThrow(TypeError);
        a.expect(() => S.u8Histogram(new Uint32Array(256), new Float32Array(4))).toThrow(TypeError);
        verify.hostileArgs(a, (v) => S.u8Histogram(new Uint32Array(256), v));
    });
});

m.fn("u8MinMax", (t) => {
    t.it("matches a scalar model over awkward sizes", (a) => {
        for (const n of SIZES.filter((x) => x > 0)) {
            const src = bytes(n);
            let lo = 255, hi = 0;
            for (const v of src) { if (v < lo) lo = v; if (v > hi) hi = v; }
            a.expect(S.u8MinMax(src)).toEqual([lo, hi]);
        }
    });
    t.it("rejects an empty array, wrong types and hostile arguments", (a) => {
        a.expect(() => S.u8MinMax(new Uint8Array(0))).toThrow(RangeError);
        a.expect(() => S.u8MinMax(new Float32Array(2))).toThrow(TypeError);
        verify.hostileArgs(a, (v) => S.u8MinMax(v));
    });
});

m.fn("u8MeanStd", (t) => {
    t.it("matches an exact BigInt model within double rounding", (a) => {
        for (const n of [1, 2, 7, 64, 1000, 70000]) {
            const src = bytes(n);
            let sum = 0n, sq = 0n;
            for (const v of src) { sum += BigInt(v); sq += BigInt(v * v); }
            const N = BigInt(n), num = N * sq - sum * sum;
            const [mean, std] = S.u8MeanStd(src);
            a.expect(Math.abs(mean - Number(sum) / n) <= 1e-12 * Math.max(1, mean)).toBe(true);
            a.expect(Math.abs(std - Math.sqrt(Number(num) / (n * n))) <= 1e-9 * Math.max(1, std)).toBe(true);
        }
    });
    t.it("is exact for constant data and for the widest spread", (a) => {
        a.expect(S.u8MeanStd(new Uint8Array(100000).fill(255))).toEqual([255, 0]);
        const two = new Uint8Array(1000); two.fill(255, 500);
        a.expect(S.u8MeanStd(two)).toEqual([127.5, 127.5]);
    });
    t.it("rejects an empty array, wrong types and hostile arguments", (a) => {
        a.expect(() => S.u8MeanStd(new Uint8Array(0))).toThrow(RangeError);
        a.expect(() => S.u8MeanStd(new Float64Array(2))).toThrow(TypeError);
        verify.hostileArgs(a, (v) => S.u8MeanStd(v));
    });
});

m.fn("summedAreaSq2D", (t) => {
    t.it("holds running sums of squares, exact for u8, and returns out", (a) => {
        for (const [w, h] of [[1, 1], [5, 3], [16, 16], [33, 7]]) {
            const src = bytes(w * h), o = new Float64Array((w + 1) * (h + 1));
            a.expect(S.summedAreaSq2D(o, src, w, h)).toBe(o);
            const want = new Float64Array((w + 1) * (h + 1));
            for (let y = 0; y < h; y++)
                for (let x = 0; x < w; x++) want[(y + 1) * (w + 1) + x + 1] = src[y * w + x] ** 2 + want[y * (w + 1) + x + 1] + want[(y + 1) * (w + 1) + x] - want[y * (w + 1) + x];
            a.expect(Array.from(o)).toEqual(Array.from(want));
        }
        const f = floats(12), o = new Float64Array(20);
        S.summedAreaSq2D(o, f, 4, 3);
        let tot = 0; for (const v of f) tot += v * v;
        a.expect(Math.abs(o[19] - tot) < 1e-9).toBe(true);
    });
    t.it("rejects wrong sizes, types, overlap and hostile arguments", (a) => {
        a.expect(() => S.summedAreaSq2D(new Float64Array(11), new Uint8Array(6), 2, 3)).toThrow(RangeError);
        a.expect(() => S.summedAreaSq2D(new Float32Array(12), new Uint8Array(6), 2, 3)).toThrow(TypeError);
        a.expect(() => S.summedAreaSq2D(new Float64Array(12), new Uint8Array(6), 0, 3)).toThrow();
        verify.hostileArgs(a, (v) => S.summedAreaSq2D(v, new Uint8Array(6), 2, 3));
    });
});

m.fn("immutableAndSharedGuards", (t) => {
    t.it("rejects immutable ArrayBuffer outputs, SharedArrayBuffer views, and allows zero-length overlap", (a) => {
        const immF32 = new Float32Array(new ArrayBuffer(16).transferToImmutable());
        a.expect(() => S.u8ToF32(immF32, new Uint8Array(4))).toThrow(TypeError);
        const immU8 = new Uint8Array(new ArrayBuffer(4).transferToImmutable());
        a.expect(() => S.f32ToU8(immU8, new Float32Array(4))).toThrow(TypeError);
        a.expect(() => S.lutU8(immU8, new Uint8Array(4), new Uint8Array(256))).toThrow(TypeError);
        const immH = new Uint32Array(new ArrayBuffer(256 * 4).transferToImmutable());
        a.expect(() => S.u8Histogram(immH, new Uint8Array(4))).toThrow(TypeError);
        const immF64 = new Float64Array(new ArrayBuffer(12 * 8).transferToImmutable());
        a.expect(() => S.summedArea2D(immF64, new Uint8Array(6), 2, 3)).toThrow(TypeError);
        a.expect(() => S.summedAreaSq2D(immF64, new Uint8Array(6), 2, 3)).toThrow(TypeError);

        const sab = new SharedArrayBuffer(256 * 4);
        a.expect(() => S.u8ToF32(new Float32Array(sab, 0, 4), new Uint8Array(4))).toThrow(TypeError);
        a.expect(() => S.u8ToF32(new Float32Array(4), new Uint8Array(sab, 0, 4))).toThrow(TypeError);
        a.expect(() => S.u8Histogram(new Uint32Array(sab, 0, 256), new Uint8Array(4))).toThrow(TypeError);
        a.expect(() => S.u8MinMax(new Uint8Array(sab, 0, 4))).toThrow(TypeError);
        a.expect(() => S.u8MeanStd(new Uint8Array(sab, 0, 4))).toThrow(TypeError);

        const z = new ArrayBuffer(16);
        a.expect(S.u8ToF32(new Float32Array(z, 0, 0), new Uint8Array(z, 0, 0))).toHaveLength(0);
    });
});

m.run();

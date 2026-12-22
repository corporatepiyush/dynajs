// covers: contract dyna:image.* -- gradientDirection, cannyEdges, harrisResponse, shiTomasiResponse, fastCorners against scalar models
import { describeModule, verify } from "dyna:test";
import * as I from "dyna:image";

const m = describeModule("dyna:image");
const swallow = (p) => { if (p && typeof p.catch === "function") p.catch(() => {}); return p; };

let seed = 0x3c6ef372;
function rnd() {
    seed ^= seed << 13; seed >>>= 0;
    seed ^= seed >>> 17;
    seed ^= seed << 5; seed >>>= 0;
    return seed / 4294967296;
}
const bytes = (n) => { const a = new Uint8Array(n); for (let i = 0; i < n; i++) a[i] = (rnd() * 256) | 0; return a; };
const floats = (n, lo = -4, hi = 4) => { const a = new Float32Array(n); for (let i = 0; i < n; i++) a[i] = lo + rnd() * (hi - lo); return a; };
const clamp = (v, n) => (v < 0 ? 0 : v >= n ? n - 1 : v);
const SHAPES = [[1, 1], [1, 6], [6, 1], [2, 2], [3, 3], [7, 5], [16, 9], [31, 17]];

function sobel(src, w, h, x, y) {
    const p = (dx, dy) => src[clamp(y + dy, h) * w + clamp(x + dx, w)];
    const gx = (p(1, -1) - p(-1, -1)) + 2 * (p(1, 0) - p(-1, 0)) + (p(1, 1) - p(-1, 1));
    const gy = (p(-1, 1) + 2 * p(0, 1) + p(1, 1)) - (p(-1, -1) + 2 * p(0, -1) + p(1, -1));
    return [gx, gy];
}

function blocks(w, h) {
    const a = new Uint8Array(w * h);
    for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) a[y * w + x] = ((x >> 3) + (y >> 3)) & 1 ? 200 : 20;
    return a;
}

function refCanny(src, w, h, low, high) {
    const mag = new Int32Array(w * h), dir = new Uint8Array(w * h);
    for (let y = 0; y < h; y++)
        for (let x = 0; x < w; x++) {
            const [gx, gy] = sobel(src, w, h, x, y), ax = Math.abs(gx), ay = Math.abs(gy);
            mag[y * w + x] = gx * gx + gy * gy;
            dir[y * w + x] = ay * 1000 <= ax * 414 ? 0 : ay * 1000 >= ax * 2414 ? 2 : (gx > 0) === (gy > 0) ? 1 : 3;
        }
    const at = (x, y) => (x < 0 || y < 0 || x >= w || y >= h ? 0 : mag[y * w + x]);
    const D = [[1, 0], [1, 1], [0, 1], [1, -1]];
    const nm = new Int32Array(w * h);
    for (let y = 0; y < h; y++)
        for (let x = 0; x < w; x++) {
            const v = mag[y * w + x], [dx, dy] = D[dir[y * w + x]];
            nm[y * w + x] = v > 0 && v > at(x - dx, y - dy) && v >= at(x + dx, y + dy) ? v : 0;
        }
    const st = new Uint8Array(w * h), stack = [];
    for (let i = 0; i < w * h; i++) {
        st[i] = nm[i] > 0 && nm[i] >= high * high ? 2 : nm[i] > 0 && nm[i] >= low * low ? 1 : 0;
        if (st[i] === 2) stack.push(i);
    }
    while (stack.length) {
        const p = stack.pop(), px = p % w, py = (p / w) | 0;
        for (let j = -1; j <= 1; j++)
            for (let k = -1; k <= 1; k++) {
                const qx = px + k, qy = py + j;
                if (qx < 0 || qy < 0 || qx >= w || qy >= h) continue;
                if (st[qy * w + qx] === 1) { st[qy * w + qx] = 2; stack.push(qy * w + qx); }
            }
    }
    return Uint8Array.from(st, (v) => (v === 2 ? 255 : 0));
}

function refTensor(src, w, h, r, k, shi) {
    const gx = new Float64Array(w * h), gy = new Float64Array(w * h);
    for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) { const [a, b] = sobel(src, w, h, x, y); gx[y * w + x] = a; gy[y * w + x] = b; }
    const out = new Float64Array(w * h);
    out.trMax = 0;
    for (let y = 0; y < h; y++)
        for (let x = 0; x < w; x++) {
            let A = 0, B = 0, C = 0;
            for (let j = Math.max(0, y - r); j <= Math.min(h - 1, y + r); j++)
                for (let i = Math.max(0, x - r); i <= Math.min(w - 1, x + r); i++) {
                    A += gx[j * w + i] ** 2; B += gx[j * w + i] * gy[j * w + i]; C += gy[j * w + i] ** 2;
                }
            out.trMax = Math.max(out.trMax, A + C);
            out[y * w + x] = shi ? 0.5 * ((A + C) - Math.sqrt((A - C) * (A - C) + 4 * B * B)) : (A * C - B * B) - k * (A + C) * (A + C);
        }
    return out;
}
const near = (got, want, rtol, atolScale) => { let mx = 0; for (const v of want) mx = Math.max(mx, Math.abs(v)); const slack = atolScale * mx + 1e-12 * want.trMax; return got.length === want.length && got.every((g, i) => Math.abs(g - want[i]) <= rtol * Math.abs(want[i]) + slack); };

const CIRCLE = [[0, -3], [1, -3], [2, -2], [3, -1], [3, 0], [3, 1], [2, 2], [1, 3], [0, 3], [-1, 3], [-2, 2], [-3, 1], [-3, 0], [-3, -1], [-2, -2], [-1, -3]];
function refFast(src, w, h, t, arc) {
    const out = new Uint8Array(w * h);
    for (let y = 3; y + 3 < h; y++)
        for (let x = 3; x + 3 < w; x++) {
            const p = src[y * w + x], cls = CIRCLE.map(([dx, dy]) => { const v = src[(y + dy) * w + x + dx]; return v > p + t ? 1 : v < p - t ? -1 : 0; });
            let hit = false;
            for (const sign of [1, -1]) {
                let best = 0, run = 0;
                for (let i = 0; i < 32; i++) { if (cls[i & 15] === sign) { run++; best = Math.max(best, run); } else run = 0; }
                if (best >= arc) hit = true;
            }
            out[y * w + x] = hit ? 255 : 0;
        }
    return out;
}

m.fn("gradientDirection", (t) => {
    t.it("matches atan2 of the Sobel gradient over awkward shapes for u8 and f32", async (a) => {
        for (const [w, h] of SHAPES)
            for (const src of [bytes(w * h), floats(w * h)]) {
                const o = new Float32Array(w * h);
                await I.gradientDirection(o, src, w, h);
                for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) { const [gx, gy] = sobel(src, w, h, x, y); a.expect(Math.abs(o[y * w + x] - Math.atan2(gy, gx)) < 1e-5).toBe(true); }
            }
    });
    t.it("gives 0 on a flat image and pi/2 on a downward ramp", async (a) => {
        const o = new Float32Array(25);
        await I.gradientDirection(o, new Uint8Array(25).fill(9), 5, 5);
        a.expect(o.every((v) => v === 0)).toBe(true);
        const ramp = new Uint8Array(25); for (let y = 0; y < 5; y++) ramp.fill(y * 10, y * 5, y * 5 + 5);
        await I.gradientDirection(o, ramp, 5, 5);
        a.expect(Math.abs(o[12] - Math.PI / 2) < 1e-6).toBe(true);
    });
    t.it("rejects wrong sizes, types, overlap and hostile arguments", async (a) => {
        await a.rejects(I.gradientDirection(new Float32Array(5), new Uint8Array(6), 2, 3), RangeError);
        await a.rejects(I.gradientDirection(new Float64Array(6), new Uint8Array(6), 2, 3), TypeError);
        await a.rejects(I.gradientDirection(new Float32Array(6), new Uint8Array(6), 0, 3));
        await a.rejects(I.gradientDirection(new Float32Array(6), new Uint8Array(6), 2), TypeError);
        const b = new Float32Array(6);
        await a.rejects(I.gradientDirection(b, new Float32Array(b.buffer), 2, 3), RangeError);
        verify.hostileArgs(a, (v) => swallow(I.gradientDirection(new Float32Array(6), v, 2, 3)));
    });
});

m.fn("cannyEdges", (t) => {
    t.it("matches the scalar model on random and blocky images, over thresholds", async (a) => {
        for (const [w, h] of [[1, 1], [2, 5], [5, 2], [8, 8], [17, 13], [40, 24]])
            for (const src of [bytes(w * h), blocks(w, h)])
                for (const [lo, hi] of [[0, 0], [50, 150], [100, 100], [200, 600], [0, 1500]]) {
                    const o = new Uint8Array(w * h);
                    await I.cannyEdges(o, src, w, h, lo, hi);
                    a.expect(Array.from(o)).toEqual(Array.from(refCanny(src, w, h, lo, hi)));
                }
    });
    t.it("finds a thin line at a block border and nothing on a flat image", async (a) => {
        const w = 16, h = 16, o = new Uint8Array(w * h);
        await I.cannyEdges(o, blocks(w, h), w, h, 100, 300);
        a.expect(o.some((v) => v === 255)).toBe(true);
        await I.cannyEdges(o, new Uint8Array(w * h).fill(80), w, h, 0, 10);
        a.expect(o.every((v) => v === 0)).toBe(true);
    });
    t.it("hysteresis keeps weak pixels connected to a strong one", async (a) => {
        const w = 12, h = 12, src = new Uint8Array(w * h);
        for (let y = 0; y < h; y++) for (let x = 6; x < w; x++) src[y * w + x] = y < 6 ? 255 : 60;
        const strongOnly = new Uint8Array(w * h), both = new Uint8Array(w * h);
        await I.cannyEdges(strongOnly, src, w, h, 1000, 1000);
        await I.cannyEdges(both, src, w, h, 100, 1000);
        a.expect(both.filter((v) => v).length >= strongOnly.filter((v) => v).length).toBe(true);
        a.expect(Array.from(both)).toEqual(Array.from(refCanny(src, w, h, 100, 1000)));
    });
    t.it("rejects wrong arguments, thresholds, sizes, types and hostile values", async (a) => {
        const o = new Uint8Array(6), s = new Uint8Array(6);
        await a.rejects(I.cannyEdges(o, s, 2, 3, 100, 50), RangeError);
        await a.rejects(I.cannyEdges(o, s, 2, 3, -1, 50), RangeError);
        await a.rejects(I.cannyEdges(o, s, 2, 3, 0, 1501), RangeError);
        await a.rejects(I.cannyEdges(o, s, 2, 3, NaN, 5));
        await a.rejects(I.cannyEdges(o, s, 3, 3, 1, 5), RangeError);
        await a.rejects(I.cannyEdges(o, new Float32Array(6), 2, 3, 1, 5), TypeError);
        await a.rejects(I.cannyEdges(o, s, 2, 3, 1), TypeError);
        await a.rejects(I.cannyEdges(o, new Uint8Array(o.buffer), 2, 3, 1, 5), RangeError);
        verify.hostileArgs(a, (v) => swallow(I.cannyEdges(new Uint8Array(6), v, 2, 3, 1, 5)));
    });
});

for (const [name, shi] of [["harrisResponse", false], ["shiTomasiResponse", true]]) {
    m.fn(name, (t) => {
        const call = (o, s, w, h, k, r) => (shi ? I.shiTomasiResponse(o, s, w, h, r) : I.harrisResponse(o, s, w, h, k, r));
        t.it("matches a scalar model over shapes, radii and kinds", async (a) => {
            for (const [w, h] of SHAPES)
                for (const r of [0, 1, 2, 5])
                    for (const src of [bytes(w * h), floats(w * h)]) {
                        const o = new Float32Array(w * h);
                        await call(o, src, w, h, 0.04, r);
                        a.expect(near(o, refTensor(src, w, h, r, 0.04, shi), 2e-4, 2e-5)).toBe(true);
                    }
        });
        t.it("is high at a corner and about zero on flat regions", async (a) => {
            const w = 16, h = 16, src = new Uint8Array(w * h);
            for (let y = 8; y < h; y++) for (let x = 8; x < w; x++) src[y * w + x] = 255;
            const o = new Float32Array(w * h);
            await call(o, src, w, h, 0.04, 1);
            a.expect(o[8 * w + 8] > 0).toBe(true);
            a.expect(Math.abs(o[2 * w + 2])).toBe(0);
            let best = 0, at = -1;
            for (let i = 0; i < o.length; i++) if (o[i] > best) { best = o[i]; at = i; }
            a.expect(Math.abs((at % w) - 8) <= 1 && Math.abs(((at / w) | 0) - 8) <= 1).toBe(true);
        });
        t.it("rejects wrong sizes, radius and type, overlap and hostile arguments", async (a) => {
            const o = new Float32Array(6), s = new Uint8Array(6);
            await a.rejects(call(new Float32Array(5), s, 2, 3, 0.04, 1), RangeError);
            await a.rejects(call(o, new Int8Array(6), 2, 3, 0.04, 1), TypeError);
            await a.rejects(call(o, s, 2, 3, 0.04, 256), RangeError);
            await a.rejects(call(o, s, 2, 3, 0.04, 1.5), TypeError);
            await a.rejects(call(o, s, 0, 3, 0.04, 1));
            await a.rejects(call(o, new Float32Array(o.buffer), 2, 3, 0.04, 1), RangeError);
            if (!shi) await a.rejects(I.harrisResponse(o, s, 2, 3, -1, 1), RangeError);
            verify.hostileArgs(a, (v) => swallow(call(new Float32Array(6), v, 2, 3, 0.04, 1)));
        });
    });
}

m.fn("fastCorners", (t) => {
    t.it("matches the scalar model for random images, thresholds and arcs", async (a) => {
        for (const [w, h] of [[7, 7], [8, 9], [20, 20], [33, 17]])
            for (const src of [bytes(w * h), blocks(w, h)])
                for (const thr of [0, 10, 40, 120])
                    for (const arc of [9, 12, 16]) {
                        const o = new Uint8Array(w * h);
                        await I.fastCorners(o, src, w, h, thr, arc);
                        a.expect(Array.from(o)).toEqual(Array.from(refFast(src, w, h, thr, arc)));
                    }
    });
    t.it("fires on an isolated bright pixel, never in the 3-pixel border, and defaults to arc 9", async (a) => {
        const w = 15, h = 15, src = new Uint8Array(w * h), o = new Uint8Array(w * h);
        src[7 * w + 7] = 255;
        await I.fastCorners(o, src, w, h, 50);
        a.expect(o[7 * w + 7]).toBe(255);
        for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) if (x < 3 || y < 3 || x >= w - 3 || y >= h - 3) a.expect(o[y * w + x]).toBe(0);
        a.expect(Array.from(o)).toEqual(Array.from(refFast(src, w, h, 50, 9)));
    });
    t.it("rejects wrong sizes, threshold, arc, types, overlap and hostile arguments", async (a) => {
        const o = new Uint8Array(49), s = new Uint8Array(49);
        await a.rejects(I.fastCorners(o, s, 7, 7, 256), RangeError);
        await a.rejects(I.fastCorners(o, s, 7, 7, -1), RangeError);
        await a.rejects(I.fastCorners(o, s, 7, 7, 10, 8), RangeError);
        await a.rejects(I.fastCorners(o, s, 7, 7, 10, 17), RangeError);
        await a.rejects(I.fastCorners(o, s, 6, 7, 10), RangeError);
        await a.rejects(I.fastCorners(o, new Float32Array(49), 7, 7, 10), TypeError);
        await a.rejects(I.fastCorners(o, new Uint8Array(o.buffer), 7, 7, 10), RangeError);
        verify.hostileArgs(a, (v) => swallow(I.fastCorners(new Uint8Array(49), v, 7, 7, 10)));
    });
});

await m.run();

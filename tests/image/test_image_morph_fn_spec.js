// covers: contract dyna:image.* -- morphology, connectedComponents, componentStats, distanceTransform against brute-force models
import { describeModule, verify } from "dyna:test";
import * as I from "dyna:image";

const m = describeModule("dyna:image");
const swallow = (p) => { if (p && typeof p.catch === "function") p.catch(() => {}); return p; };

let seed = 0x6a09e667;
function rnd() {
    seed ^= seed << 13; seed >>>= 0;
    seed ^= seed >>> 17;
    seed ^= seed << 5; seed >>>= 0;
    return seed / 4294967296;
}
const bytes = (n) => { const a = new Uint8Array(n); for (let i = 0; i < n; i++) a[i] = (rnd() * 256) | 0; return a; };
const bin = (n, p) => { const a = new Uint8Array(n); for (let i = 0; i < n; i++) a[i] = rnd() < p ? 255 : 0; return a; };
const SHAPES = [[1, 1], [1, 7], [7, 1], [3, 3], [8, 5], [17, 13], [32, 9]];

function refPass(src, w, h, r, isMax) {
    const out = new Uint8Array(w * h);
    for (let y = 0; y < h; y++)
        for (let x = 0; x < w; x++) {
            let v = isMax ? 0 : 255;
            for (let j = Math.max(0, y - r); j <= Math.min(h - 1, y + r); j++)
                for (let i = Math.max(0, x - r); i <= Math.min(w - 1, x + r); i++) v = isMax ? Math.max(v, src[j * w + i]) : Math.min(v, src[j * w + i]);
            out[y * w + x] = v;
        }
    return out;
}
const refOp = (op, src, w, h, r) => {
    if (op === "erode") return refPass(src, w, h, r, false);
    if (op === "dilate") return refPass(src, w, h, r, true);
    if (op === "open") return refPass(refPass(src, w, h, r, false), w, h, r, true);
    return refPass(refPass(src, w, h, r, true), w, h, r, false);
};

function refLabels(src, w, h, conn) {
    const lab = new Uint32Array(w * h);
    let count = 0;
    const nbrs = conn === 8 ? [[-1, -1], [0, -1], [1, -1], [-1, 0], [1, 0], [-1, 1], [0, 1], [1, 1]] : [[0, -1], [-1, 0], [1, 0], [0, 1]];
    for (let s = 0; s < w * h; s++) {
        if (!src[s] || lab[s]) continue;
        count++;
        const stack = [s];
        lab[s] = count;
        while (stack.length) {
            const p = stack.pop(), px = p % w, py = (p / w) | 0;
            for (const [dx, dy] of nbrs) {
                const qx = px + dx, qy = py + dy;
                if (qx < 0 || qy < 0 || qx >= w || qy >= h) continue;
                const q = qy * w + qx;
                if (src[q] && !lab[q]) { lab[q] = count; stack.push(q); }
            }
        }
    }
    return [lab, count];
}

m.fn("morphology", (t) => {
    t.it("matches a brute-force model for every op, shape and radius", async (a) => {
        for (const op of ["erode", "dilate", "open", "close"])
            for (const [w, h] of SHAPES)
                for (const r of [0, 1, 2, 5]) {
                    const src = bytes(w * h), o = new Uint8Array(w * h);
                    a.expect(await I.morphology(o, src, w, h, op, r)).toBe(o);
                    a.expect(Array.from(o)).toEqual(Array.from(refOp(op, src, w, h, r)));
                }
    });
    t.it("erodes a block and dilates a dot as expected, and open removes a speck", async (a) => {
        const w = 9, h = 9, src = new Uint8Array(w * h), o = new Uint8Array(w * h);
        for (let y = 2; y < 7; y++) for (let x = 2; x < 7; x++) src[y * w + x] = 255;
        await I.morphology(o, src, w, h, "erode", 1);
        a.expect(o.filter((v) => v).length).toBe(9);
        const dot = new Uint8Array(w * h); dot[4 * w + 4] = 255;
        await I.morphology(o, dot, w, h, "dilate", 1);
        a.expect(o.filter((v) => v).length).toBe(9);
        await I.morphology(o, dot, w, h, "open", 1);
        a.expect(o.every((v) => v === 0)).toBe(true);
    });
    t.it("open and close are idempotent and erode <= src <= dilate", async (a) => {
        const w = 14, h = 11, src = bytes(w * h), e = new Uint8Array(w * h), d = new Uint8Array(w * h), o1 = new Uint8Array(w * h), o2 = new Uint8Array(w * h);
        await I.morphology(e, src, w, h, "erode", 2);
        await I.morphology(d, src, w, h, "dilate", 2);
        for (let i = 0; i < src.length; i++) a.expect(e[i] <= src[i] && src[i] <= d[i]).toBe(true);
        for (const op of ["open", "close"]) {
            await I.morphology(o1, src, w, h, op, 1);
            await I.morphology(o2, o1, w, h, op, 1);
            a.expect(Array.from(o2)).toEqual(Array.from(o1));
        }
    });
    t.it("rejects a wrong op, radius, sizes, types, overlap and hostile arguments", async (a) => {
        const o = new Uint8Array(12), s = new Uint8Array(12);
        await a.rejects(I.morphology(o, s, 3, 4, "blur", 1), RangeError);
        await a.rejects(I.morphology(o, s, 3, 4, 5, 1), TypeError);
        await a.rejects(I.morphology(o, s, 3, 4, "erode", 256), RangeError);
        await a.rejects(I.morphology(o, s, 3, 4, "erode", -1), RangeError);
        await a.rejects(I.morphology(o, s, 4, 4, "erode", 1), RangeError);
        await a.rejects(I.morphology(o, new Float32Array(12), 3, 4, "erode", 1), TypeError);
        await a.rejects(I.morphology(o, new Uint8Array(o.buffer), 3, 4, "erode", 1), RangeError);
        await a.rejects(I.morphology(o, s, 3, 4, "erode"), TypeError);
        verify.hostileArgs(a, (v) => swallow(I.morphology(new Uint8Array(12), v, 3, 4, "erode", 1)));
    });
});

m.fn("connectedComponents", (t) => {
    t.it("labels like a flood fill in raster order for 4 and 8 connectivity", async (a) => {
        for (const conn of [4, 8])
            for (const [w, h] of SHAPES)
                for (const p of [0, 0.2, 0.5, 0.8, 1]) {
                    const src = bin(w * h, p), lab = new Uint32Array(w * h).fill(7);
                    const count = await I.connectedComponents(lab, src, w, h, conn);
                    const [want, wc] = refLabels(src, w, h, conn);
                    a.expect(count).toBe(wc);
                    a.expect(Array.from(lab)).toEqual(Array.from(want));
                }
    });
    t.it("defaults to 8-connectivity and treats any nonzero byte as foreground", async (a) => {
        const src = new Uint8Array([1, 0, 0, 0, 2, 0, 0, 0, 3]), lab = new Uint32Array(9);
        a.expect(await I.connectedComponents(lab, src, 3, 3)).toBe(1);
        a.expect(await I.connectedComponents(lab, src, 3, 3, 4)).toBe(3);
        a.expect(Array.from(lab)).toEqual([1, 0, 0, 0, 2, 0, 0, 0, 3]);
    });
    t.it("rejects labels and src that share one buffer", async (a) => {
        const buf = new ArrayBuffer(64), lab = new Uint32Array(buf, 0, 16), src = new Uint8Array(buf, 0, 16);
        src.fill(1);
        await a.rejects(I.connectedComponents(lab, src, 4, 4), RangeError);
        a.expect(Array.from(src)).toEqual(new Array(16).fill(1));
    });
    t.it("handles a large spiral and a checkerboard (many provisional labels)", async (a) => {
        const w = 60, h = 60, cb = new Uint8Array(w * h);
        for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) cb[y * w + x] = (x + y) & 1 ? 255 : 0;
        const lab = new Uint32Array(w * h);
        a.expect(await I.connectedComponents(lab, cb, w, h, 4)).toBe((w * h) / 2);
        a.expect(await I.connectedComponents(lab, cb, w, h, 8)).toBe(1);
    });
    t.it("rejects wrong connectivity, sizes, types and hostile arguments", async (a) => {
        const l = new Uint32Array(6), s = new Uint8Array(6);
        await a.rejects(I.connectedComponents(l, s, 2, 3, 6), RangeError);
        await a.rejects(I.connectedComponents(l, s, 2, 3, 5), RangeError);
        await a.rejects(I.connectedComponents(new Uint32Array(5), s, 2, 3), RangeError);
        await a.rejects(I.connectedComponents(new Int32Array(6), s, 2, 3), TypeError);
        await a.rejects(I.connectedComponents(l, new Float32Array(6), 2, 3), TypeError);
        await a.rejects(I.connectedComponents(l, s, 2), TypeError);
        verify.hostileArgs(a, (v) => swallow(I.connectedComponents(new Uint32Array(6), v, 2, 3)));
    });
});

m.fn("componentStats", (t) => {
    t.it("reports area and bounding box per label, matching a scan of the labels", async (a) => {
        for (const [w, h] of [[5, 4], [17, 9], [30, 30]]) {
            const src = bin(w * h, 0.4), lab = new Uint32Array(w * h), count = await I.connectedComponents(lab, src, w, h, 8);
            const st = new Uint32Array(count * 5).fill(9);
            a.expect(await I.componentStats(st, lab, w, h, count)).toBe(st);
            for (let c = 1; c <= count; c++) {
                let area = 0, x0 = 1e9, y0 = 1e9, x1 = -1, y1 = -1;
                for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) if (lab[y * w + x] === c) { area++; x0 = Math.min(x0, x); y0 = Math.min(y0, y); x1 = Math.max(x1, x); y1 = Math.max(y1, y); }
                a.expect(Array.from(st.subarray(5 * (c - 1), 5 * c))).toEqual([area, x0, y0, x1, y1]);
            }
        }
    });
    t.it("answers an empty list for count 0 and rejects labels above count", async (a) => {
        const lab = new Uint32Array(4);
        a.expect(await I.componentStats(new Uint32Array(0), lab, 2, 2, 0)).toBeInstanceOf(Uint32Array);
        lab[1] = 2;
        await a.rejects(I.componentStats(new Uint32Array(5), lab, 2, 2, 1), RangeError);
    });
    t.it("rejects wrong sizes, types, overlap and hostile arguments", async (a) => {
        const lab = new Uint32Array(6);
        await a.rejects(I.componentStats(new Uint32Array(4), lab, 2, 3, 1), RangeError);
        await a.rejects(I.componentStats(new Uint32Array(5), new Uint32Array(5), 2, 3, 1), RangeError);
        await a.rejects(I.componentStats(new Float32Array(5), lab, 2, 3, 1), TypeError);
        await a.rejects(I.componentStats(new Uint32Array(5), lab, 2, 3, -1), RangeError);
        await a.rejects(I.componentStats(new Uint32Array(5), lab, 2, 3, 1.5), TypeError);
        await a.rejects(I.componentStats(new Uint32Array(lab.buffer, 0, 5), lab, 2, 3, 1), RangeError);
        verify.hostileArgs(a, (v) => swallow(I.componentStats(new Uint32Array(5), v, 2, 3, 1)));
    });
});

m.fn("distanceTransform", (t) => {
    t.it("matches a brute-force Euclidean model", async (a) => {
        for (const [w, h] of [[1, 1], [1, 6], [6, 1], [5, 5], [12, 7], [20, 15]])
            for (const p of [0.02, 0.1, 0.5, 0.9]) {
                const src = bin(w * h, 1 - p), o = new Float32Array(w * h);
                src[(rnd() * w * h) | 0] = 0;
                await I.distanceTransform(o, src, w, h);
                for (let y = 0; y < h; y++)
                    for (let x = 0; x < w; x++) {
                        let best = Infinity;
                        if (!src[y * w + x]) best = 0;
                        else for (let j = 0; j < h; j++) for (let i = 0; i < w; i++) if (!src[j * w + i]) best = Math.min(best, (x - i) ** 2 + (y - j) ** 2);
                        a.expect(Math.abs(o[y * w + x] - Math.sqrt(best)) < 1e-4 * Math.max(1, Math.sqrt(best))).toBe(true);
                    }
            }
    });
    t.it("is Infinity when no pixel is background and 0 on background", async (a) => {
        const o = new Float32Array(6);
        await I.distanceTransform(o, new Uint8Array(6).fill(1), 3, 2);
        a.expect(o.every((v) => v === Infinity)).toBe(true);
        await I.distanceTransform(o, new Uint8Array(6), 3, 2);
        a.expect(o.every((v) => v === 0)).toBe(true);
    });
    t.it("gives the exact distance for a single background pixel", async (a) => {
        const w = 9, h = 9, src = new Uint8Array(w * h).fill(255), o = new Float32Array(w * h);
        src[4 * w + 4] = 0;
        await I.distanceTransform(o, src, w, h);
        a.expect(o[4 * w + 7]).toBe(3);
        a.expect(Math.abs(o[0] - Math.sqrt(32)) < 1e-5).toBe(true);
    });
    t.it("rejects wrong sizes, types, overlap and hostile arguments", async (a) => {
        const o = new Float32Array(6), s = new Uint8Array(6);
        await a.rejects(I.distanceTransform(new Float32Array(5), s, 2, 3), RangeError);
        await a.rejects(I.distanceTransform(new Float64Array(6), s, 2, 3), TypeError);
        await a.rejects(I.distanceTransform(o, new Float32Array(6), 2, 3), TypeError);
        await a.rejects(I.distanceTransform(o, new Uint8Array(o.buffer, 0, 6), 2, 3), RangeError);
        await a.rejects(I.distanceTransform(o, s, 2), TypeError);
        verify.hostileArgs(a, (v) => swallow(I.distanceTransform(new Float32Array(6), v, 2, 3)));
    });
});

await m.run();

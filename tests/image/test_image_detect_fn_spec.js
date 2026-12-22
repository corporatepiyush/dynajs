// covers: contract dyna:image.* -- iouMatrix, nms, templateMatchNcc against scalar models
import { describeModule, verify } from "dyna:test";
import { exec, args } from "dyna:sys";
import * as I from "dyna:image";

const m = describeModule("dyna:image");
const swallow = (p) => { if (p && typeof p.catch === "function") p.catch(() => {}); return p; };

let seed = 0x9b05688c;
function rnd() {
    seed ^= seed << 13; seed >>>= 0;
    seed ^= seed >>> 17;
    seed ^= seed << 5; seed >>>= 0;
    return seed / 4294967296;
}
const bytes = (n) => { const a = new Uint8Array(n); for (let i = 0; i < n; i++) a[i] = (rnd() * 256) | 0; return a; };
const boxes = (n) => { const a = new Float32Array(4 * n); for (let i = 0; i < n; i++) { const x = rnd() * 50, y = rnd() * 50; a[4 * i] = x; a[4 * i + 1] = y; a[4 * i + 2] = x + rnd() * 30; a[4 * i + 3] = y + rnd() * 30; } return a; };

function refIou(a, ai, b, bi) {
    const A = a.subarray(4 * ai, 4 * ai + 4), B = b.subarray(4 * bi, 4 * bi + 4);
    const aa = Math.max(0, A[2] - A[0]) * Math.max(0, A[3] - A[1]), ba = Math.max(0, B[2] - B[0]) * Math.max(0, B[3] - B[1]);
    const ix = Math.min(A[2], B[2]) - Math.max(A[0], B[0]), iy = Math.min(A[3], B[3]) - Math.max(A[1], B[1]);
    const inter = Math.max(0, ix) * Math.max(0, iy), uni = aa + ba - inter;
    return uni > 0 ? inter / uni : 0;
}

m.fn("iouMatrix", (t) => {
    t.it("matches a scalar model for random box sets including empty and inverted boxes", async (a) => {
        for (const [na, nb] of [[0, 0], [1, 1], [3, 5], [8, 2], [20, 20]]) {
            const A = boxes(na), B = boxes(nb);
            if (na > 2) { A[2] = A[0]; A[3] = A[1]; A[6] = A[4] - 1; }
            const o = new Float32Array(na * nb);
            a.expect(await I.iouMatrix(o, A, B)).toBe(o);
            for (let i = 0; i < na; i++) for (let j = 0; j < nb; j++) a.expect(Math.abs(o[i * nb + j] - refIou(A, i, B, j)) < 1e-5).toBe(true);
        }
    });
    t.it("is 1 for identical boxes, 0 for disjoint ones and 0.25 for a half-overlap case", async (a) => {
        const A = new Float32Array([0, 0, 10, 10, 20, 20, 30, 30]), B = new Float32Array([0, 0, 10, 10, 0, 0, 5, 10]), o = new Float32Array(4);
        await I.iouMatrix(o, A, B);
        a.expect(o[0]).toBe(1);
        a.expect(o[2]).toBe(0);
        a.expect(o[3]).toBe(0);
        a.expect(Math.abs(o[1] - 0.5) < 1e-6).toBe(true);
    });
    t.it("rejects ragged boxes, wrong output size, types, overlap and hostile arguments", async (a) => {
        const A = new Float32Array(8), B = new Float32Array(4);
        await a.rejects(I.iouMatrix(new Float32Array(2), new Float32Array(7), B), RangeError);
        await a.rejects(I.iouMatrix(new Float32Array(3), A, B), RangeError);
        await a.rejects(I.iouMatrix(new Float64Array(2), A, B), TypeError);
        await a.rejects(I.iouMatrix(new Float32Array(2), new Float64Array(8), B), TypeError);
        await a.rejects(I.iouMatrix(new Float32Array(A.buffer, 0, 2), A, B), RangeError);
        await a.rejects(I.iouMatrix(new Float32Array(2), A), TypeError);
        verify.hostileArgs(a, (v) => swallow(I.iouMatrix(new Float32Array(2), v, B)));
    });
});

m.fn("nms", (t) => {
    const refNms = (bx, sc, thr) => {
        const n = sc.length, order = Array.from({ length: n }, (_, i) => i).sort((p, q) => (sc[q] - sc[p]) || (p - q)), dead = new Array(n).fill(false), keep = [];
        for (let i = 0; i < n; i++) {
            if (dead[i]) continue;
            keep.push(order[i]);
            for (let j = i + 1; j < n; j++) if (!dead[j] && refIou(bx, order[i], bx, order[j]) > thr) dead[j] = true;
        }
        return keep;
    };
    t.it("matches a greedy scalar model for random boxes and thresholds", async (a) => {
        for (const n of [1, 2, 5, 30, 200])
            for (const thr of [0, 0.1, 0.5, 0.9, 1]) {
                const bx = boxes(n), sc = new Float32Array(n);
                for (let i = 0; i < n; i++) sc[i] = (rnd() * 5) | 0;
                const keep = new Uint32Array(n), c = await I.nms(keep, bx, sc, thr);
                a.expect(Array.from(keep.subarray(0, c))).toEqual(refNms(bx, sc, thr));
            }
    });
    t.it("keeps the best of overlapping boxes, breaks score ties by lower index and handles zero boxes", async (a) => {
        const bx = new Float32Array([0, 0, 10, 10, 1, 1, 11, 11, 50, 50, 60, 60]), sc = new Float32Array([0.5, 0.9, 0.1]), keep = new Uint32Array(3);
        a.expect(await I.nms(keep, bx, sc, 0.3)).toBe(2);
        a.expect(Array.from(keep.subarray(0, 2))).toEqual([1, 2]);
        const tie = new Float32Array([1, 1, 1]), k2 = new Uint32Array(3);
        await I.nms(k2, new Float32Array([0, 0, 10, 10, 0, 0, 10, 10, 0, 0, 10, 10]), tie, 0.5);
        a.expect(k2[0]).toBe(0);
        a.expect(await I.nms(new Uint32Array(0), new Float32Array(0), new Float32Array(0), 0.5)).toBe(0);
    });
    t.it("rejects NaN scores, wrong sizes, types, threshold, overlap and hostile arguments", async (a) => {
        const bx = new Float32Array(8), sc = new Float32Array(2), keep = new Uint32Array(2);
        await a.rejects(I.nms(keep, bx, new Float32Array([NaN, 1]), 0.5), RangeError);
        await a.rejects(I.nms(new Uint32Array(1), bx, sc, 0.5), RangeError);
        await a.rejects(I.nms(keep, bx, new Float32Array(3), 0.5), RangeError);
        await a.rejects(I.nms(keep, new Float32Array(7), sc, 0.5), RangeError);
        await a.rejects(I.nms(keep, bx, sc, 1.5), RangeError);
        await a.rejects(I.nms(keep, bx, sc, NaN));
        await a.rejects(I.nms(new Int32Array(2), bx, sc, 0.5), TypeError);
        await a.rejects(I.nms(keep, bx, new Float64Array(2), 0.5), TypeError);
        await a.rejects(I.nms(new Uint32Array(sc.buffer), bx, sc, 0.5), RangeError);
        verify.hostileArgs(a, (v) => swallow(I.nms(new Uint32Array(2), v, new Float32Array(2), 0.5)));
    });
    t.it("enforces the maximum box count (65536 allowed, 65537 rejected)", async (a) => {
        const okN = 65536;
        const okBoxes = new Float32Array(4 * okN);
        for (let i = 0; i < okN; i++) { okBoxes[4 * i + 2] = 10; okBoxes[4 * i + 3] = 10; }
        const okScores = new Float32Array(okN).fill(1);
        const okKeep = new Uint32Array(okN);
        a.expect(await I.nms(okKeep, okBoxes, okScores, 0.5)).toBe(1);
        a.expect(okKeep[0]).toBe(0);
        const overN = 65537;
        await a.rejects(I.nms(new Uint32Array(overN), new Float32Array(4 * overN), new Float32Array(overN), 0.5), RangeError);
    });
    t.it("honors --timeout-ms interrupt with disjoint boxes", (a) => {
        const code = 'import * as I from "dyna:image"; const n = 65536, bx = new Float32Array(4 * n), sc = new Float32Array(n), k = new Uint32Array(n); for (let i = 0; i < n; i++) { bx[4 * i] = i * 10; bx[4 * i + 2] = i * 10 + 1; bx[4 * i + 3] = 1; sc[i] = 1; } await I.nms(k, bx, sc, 0.5);';
        const r = exec(args()[0], ["--timeout-ms", "80", "-m", "-e", code], { timeoutMs: 8000, encoding: "utf8" });
        const out = (r.stdout || "") + (r.stderr || "");
        a.expect(!r.timedOut && r.status !== 0 && r.status !== 113 && /interrupt/i.test(out)).toBe(true);
    });
});

m.fn("templateMatchNcc", (t) => {
    const refNcc = (src, sw, sh, tp, tw, th) => {
        const ow = sw - tw + 1, oh = sh - th + 1, out = new Float64Array(ow * oh), n = tw * th;
        let st = 0n, stt = 0n;
        for (const v of tp) { st += BigInt(v); stt += BigInt(v * v); }
        const tv = BigInt(n) * stt - st * st;
        for (let y = 0; y < oh; y++)
            for (let x = 0; x < ow; x++) {
                let si = 0n, sii = 0n, sit = 0n;
                for (let j = 0; j < th; j++) for (let i = 0; i < tw; i++) { const a = BigInt(src[(y + j) * sw + x + i]), b = BigInt(tp[j * tw + i]); si += a; sii += a * a; sit += a * b; }
                const num = BigInt(n) * sit - si * st, iv = BigInt(n) * sii - si * si, den = Math.sqrt(Number(iv) * Number(tv));
                out[y * ow + x] = den === 0 ? 0 : Number(num) / den;
            }
        return out;
    };
    t.it("matches an exact BigInt model for random images and templates", async (a) => {
        for (const [sw, sh, tw, th] of [[1, 1, 1, 1], [5, 5, 5, 5], [8, 6, 3, 2], [20, 15, 4, 4], [12, 12, 1, 7]]) {
            const src = bytes(sw * sh), tp = bytes(tw * th), o = new Float32Array((sw - tw + 1) * (sh - th + 1));
            a.expect(await I.templateMatchNcc(o, src, sw, sh, tp, tw, th)).toBe(o);
            const want = refNcc(src, sw, sh, tp, tw, th);
            for (let i = 0; i < o.length; i++) a.expect(Math.abs(o[i] - want[i]) < 1e-6).toBe(true);
        }
    });
    t.it("peaks at 1 where the template was cut from, is brightness and contrast invariant, and 0 for flat patches", async (a) => {
        const sw = 24, sh = 18, src = bytes(sw * sh), tw = 5, th = 4, tp = new Uint8Array(tw * th);
        for (let j = 0; j < th; j++) for (let i = 0; i < tw; i++) tp[j * tw + i] = src[(6 + j) * sw + 9 + i];
        const o = new Float32Array((sw - tw + 1) * (sh - th + 1));
        await I.templateMatchNcc(o, src, sw, sh, tp, tw, th);
        const ow = sw - tw + 1;
        a.expect(Math.abs(o[6 * ow + 9] - 1) < 1e-6).toBe(true);
        const scaled = Uint8Array.from(tp, (v) => Math.min(255, (v >> 1) + 20));
        await I.templateMatchNcc(o, src, sw, sh, scaled, tw, th);
        a.expect(o[6 * ow + 9] > 0.95).toBe(true);
        await I.templateMatchNcc(o, new Uint8Array(sw * sh).fill(7), sw, sh, tp, tw, th);
        a.expect(o.every((v) => v === 0)).toBe(true);
    });
    t.it("rejects a template that does not fit, wrong sizes, types, overlap and hostile arguments", async (a) => {
        const o = new Float32Array(4), s = new Uint8Array(9), tp = new Uint8Array(4);
        await a.rejects(I.templateMatchNcc(o, s, 3, 3, new Uint8Array(16), 4, 4), RangeError);
        await a.rejects(I.templateMatchNcc(new Float32Array(3), s, 3, 3, tp, 2, 2), RangeError);
        await a.rejects(I.templateMatchNcc(o, new Uint8Array(8), 3, 3, tp, 2, 2), RangeError);
        await a.rejects(I.templateMatchNcc(o, s, 3, 3, new Uint8Array(3), 2, 2), RangeError);
        await a.rejects(I.templateMatchNcc(new Float64Array(4), s, 3, 3, tp, 2, 2), TypeError);
        await a.rejects(I.templateMatchNcc(o, new Float32Array(9), 3, 3, tp, 2, 2), TypeError);
        await a.rejects(I.templateMatchNcc(o, s, 3, 3, tp, 0, 2));
        await a.rejects(I.templateMatchNcc(o, new Uint8Array(o.buffer), 3, 3, tp, 2, 2), RangeError);
        verify.hostileArgs(a, (v) => swallow(I.templateMatchNcc(new Float32Array(4), v, 3, 3, tp, 2, 2)));
    });
    t.it("enforces the exact 2^28 work cap (2^28 allowed, above rejected)", async (a) => {
        const swOk = 543, shOk = 543, tw = 32, th = 32;
        const owOk = swOk - tw + 1, ohOk = shOk - th + 1;
        const okOut = new Float32Array(owOk * ohOk);
        await I.templateMatchNcc(okOut, new Uint8Array(swOk * shOk), swOk, shOk, new Uint8Array(tw * th), tw, th);
        a.expect(okOut[0]).toBe(0);
        const swOver = 544, shOver = 543;
        const owOver = swOver - tw + 1, ohOver = shOver - th + 1;
        await a.rejects(I.templateMatchNcc(new Float32Array(owOver * ohOver), new Uint8Array(swOver * shOver), swOver, shOver, new Uint8Array(tw * th), tw, th), RangeError);
    });
    t.it("honors --timeout-ms interrupt during correlation", (a) => {
        const code = 'import * as I from "dyna:image"; const sw = 543, sh = 543, tw = 32, th = 32, o = new Float32Array(512 * 512), s = new Uint8Array(sw * sh), t = new Uint8Array(tw * th); for (;;) await I.templateMatchNcc(o, s, sw, sh, t, tw, th);';
        const r = exec(args()[0], ["--timeout-ms", "80", "-m", "-e", code], { timeoutMs: 8000, encoding: "utf8" });
        const out = (r.stdout || "") + (r.stderr || "");
        a.expect(!r.timedOut && r.status !== 0 && r.status !== 113 && /interrupt/i.test(out)).toBe(true);
    });
    t.it("rejects immutable ArrayBuffer outputs and SharedArrayBuffer views", async (a) => {
        const immF32 = new Float32Array(new ArrayBuffer(16).transferToImmutable());
        await a.rejects(I.templateMatchNcc(immF32, new Uint8Array(9), 3, 3, new Uint8Array(4), 2, 2), TypeError);
        await a.rejects(I.iouMatrix(immF32, new Float32Array(8), new Float32Array(8)), TypeError);
        const immU32 = new Uint32Array(new ArrayBuffer(8).transferToImmutable());
        await a.rejects(I.nms(immU32, new Float32Array(8), new Float32Array(2), 0.5), TypeError);

        const sab = new SharedArrayBuffer(64);
        await a.rejects(I.templateMatchNcc(new Float32Array(sab, 0, 4), new Uint8Array(9), 3, 3, new Uint8Array(4), 2, 2), TypeError);
        await a.rejects(I.templateMatchNcc(new Float32Array(4), new Uint8Array(sab, 0, 9), 3, 3, new Uint8Array(4), 2, 2), TypeError);
        await a.rejects(I.nms(new Uint32Array(sab, 0, 2), new Float32Array(8), new Float32Array(2), 0.5), TypeError);
    });
});

await m.run();

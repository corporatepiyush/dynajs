// covers: contract dyna:simd.tokenMerge -- ToMe bipartite soft matching differential and rejections
import { tokenMerge } from "dyna:simd";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:simd-token-merge");

function refToMe(tokens, n, d, r, sizes) {
    const sz = sizes ? Array.from(sizes) : new Array(n).fill(1);
    if (r === 0) return { out: Array.from(tokens), outSizes: sz };
    const norm = [];
    for (let i = 0; i < n; i++) {
        let sq = 0;
        for (let j = 0; j < d; j++) sq += tokens[i * d + j] ** 2;
        const inv = sq > 0 ? 1 / Math.sqrt(sq) : 0;
        norm.push(Array.from({ length: d }, (_, j) => tokens[i * d + j] * inv));
    }
    const nA = (n + 1) >> 1, nB = n >> 1;
    const edges = [];
    for (let ai = 0; ai < nA; ai++) {
        let bestBi = 0, bestS = -Infinity;
        for (let bi = 0; bi < nB; bi++) {
            let s = 0;
            for (let j = 0; j < d; j++) s += norm[ai * 2][j] * norm[bi * 2 + 1][j];
            if (bi === 0 || s > bestS) { bestS = s; bestBi = bi; }
        }
        edges.push({ ai, bi: bestBi, s: bestS });
    }
    edges.sort((a, b) => (b.s - a.s) || (a.ai - b.ai));
    const dst = new Map();
    for (let e = 0; e < r; e++) dst.set(edges[e].ai, edges[e].bi);
    const out = [], outSizes = [];
    for (let ai = 0; ai < nA; ai++) {
        if (dst.has(ai)) continue;
        for (let j = 0; j < d; j++) out.push(tokens[ai * 2 * d + j]);
        outSizes.push(sz[ai * 2]);
    }
    for (let bi = 0; bi < nB; bi++) {
        let ws = sz[bi * 2 + 1];
        const acc = Array.from({ length: d }, (_, j) => tokens[(bi * 2 + 1) * d + j] * ws);
        for (const [ai, tb] of dst.entries()) {
            if (tb !== bi) continue;
            const wa = sz[ai * 2];
            ws += wa;
            for (let j = 0; j < d; j++) acc[j] += tokens[ai * 2 * d + j] * wa;
        }
        for (let j = 0; j < d; j++) out.push(acc[j] / ws);
        outSizes.push(ws);
    }
    return { out, outSizes };
}

m.fn("tokenMerge", (t) => {
    t.it("matches pure-JS ToMe reference, preserves mass, handles r=0 and r=floor(n/2), and zero-norm tokens", (a) => {
        const n = 9, d = 5;
        const tokens = Float32Array.from({ length: n * d }, (_, i) => Math.sin(i * 1.37 + 0.2));
        const sizes = Float32Array.from({ length: n }, (_, i) => 1 + (i % 3));
        for (const r of [0, 1, 2, 4]) {
            const out = new Float32Array((n - r) * d);
            const osz = new Float32Array(n - r);
            a.expect(tokenMerge(out, tokens, n, d, r, sizes, osz)).toBe(out);
            const ref = refToMe(tokens, n, d, r, sizes);
            a.expect(out).toBeAllClose(Float32Array.from(ref.out), 1e-5, 1e-5);
            a.expect(osz).toBeAllClose(Float32Array.from(ref.outSizes), 1e-6, 1e-6);
            const massIn = sizes.reduce((s, v) => s + v, 0);
            const massOut = osz.reduce((s, v) => s + v, 0);
            a.expect(Math.abs(massOut - massIn) < 1e-5).toBe(true);
        }

        // Zero-norm tokens merge safely without NaN
        const ztok = new Float32Array(4 * 3);
        const zout = new Float32Array(3 * 3);
        tokenMerge(zout, ztok, 4, 3, 1);
        for (let i = 0; i < zout.length; i++) a.expect(zout[i]).toBe(0);

        // Tie-breaking determinism: lowest ai wins on equal cosine score
        const tie = new Float32Array([1, 0, 1, 0, 0, 1, 0, 1]);
        const tout = new Float32Array(3 * 2);
        const tsz = new Float32Array(3);
        tokenMerge(tout, tie, 4, 2, 1, null, tsz);
        a.expect(Array.from(tsz)).toEqual([1, 2, 1]);
        a.expect(Array.from(tout)).toEqual([0, 1, 1, 0, 0, 1]);
    });

    t.it("rejects bad bounds, invalid sizes, overlap, SAB, detached, and immutable buffers", (a) => {
        const tok = new Float32Array(12), out = new Float32Array(12);
        a.expect(() => tokenMerge()).toThrow(/expected/i);
        a.expect(() => tokenMerge(out, tok, 1, 3, 0)).toThrow(RangeError);
        a.expect(() => tokenMerge(out, tok, 4, 0, 0)).toThrow(RangeError);
        a.expect(() => tokenMerge(out, tok, 4, 3, 3)).toThrow(/floor/i);
        a.expect(() => tokenMerge(new Float32Array(2), tok, 4, 3, 1)).toThrow(/out must hold/i);
        a.expect(() => tokenMerge(out, new Float32Array(2), 4, 3, 1)).toThrow(/tokens must hold/i);
        a.expect(() => tokenMerge(out, tok, 4, 3, 1, new Float32Array(2))).toThrow(/sizes must hold/i);
        a.expect(() => tokenMerge(out, tok, 4, 3, 1, new Float32Array([1, 0, 1, 1]))).toThrow(/invalid sizes/i);
        a.expect(() => tokenMerge(out, tok, 4, 3, 1, new Float32Array([1, NaN, 1, 1]))).toThrow(/invalid sizes/i);
        a.expect(() => tokenMerge(out, tok, 4, 3, 1, null, new Float32Array(1))).toThrow(/outSizes/i);
        a.expect(() => tokenMerge(tok.subarray(0, 9), tok, 4, 3, 1)).toThrow(/overlap/i);
        a.expect(() => tokenMerge(out, tok, 4, 3, 1, null, out.subarray(0, 3))).toThrow(/overlap/i);
        const imm = new Float32Array(new ArrayBuffer(36).transferToImmutable());
        a.expect(() => tokenMerge(imm, tok, 4, 3, 1)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(36);
        a.expect(() => tokenMerge(new Float32Array(sab), tok, 4, 3, 1)).toThrow(TypeError);
        const det = new Float32Array(9);
        det.buffer.transfer();
        a.expect(() => tokenMerge(det, tok, 4, 3, 1)).toThrow(TypeError);
    });
});

m.run();

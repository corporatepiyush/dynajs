// covers: contract dyna:nn.attention
import { attention } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-attention");

function refAttention(q, k, v, nq, nk, dh, scale, keep = null) {
    const out = new Float32Array(nq * dh);
    for (let i = 0; i < nq; i++) {
        const scores = new Float64Array(nk);
        let mx = -Infinity;
        for (let j = 0; j < nk; j++) {
            if (keep && !keep[j]) {
                scores[j] = -Infinity;
                continue;
            }
            let s = 0;
            for (let d = 0; d < dh; d++) s += q[i * dh + d] * k[j * dh + d];
            scores[j] = s * scale;
            if (scores[j] > mx) mx = scores[j];
        }
        if (mx === -Infinity) continue;
        let denom = 0;
        for (let j = 0; j < nk; j++) {
            scores[j] = scores[j] === -Infinity ? 0 : Math.exp(scores[j] - mx);
            denom += scores[j];
        }
        for (let d = 0; d < dh; d++) {
            let acc = 0;
            for (let j = 0; j < nk; j++) acc += scores[j] * v[j * dh + d];
            out[i * dh + d] = acc / denom;
        }
    }
    return out;
}

m.fn("attention", (t) => {
    t.it("matches online-softmax reference with keep mask and custom scale/strides", (a) => {
        const nq = 3, nk = 5, dh = 4;
        const q = Float32Array.from({ length: nq * dh }, (_, i) => Math.sin(i + 1));
        const k = Float32Array.from({ length: nk * dh }, (_, i) => Math.cos(i + 2));
        const v = Float32Array.from({ length: nk * dh }, (_, i) => (i % 5) * 0.3 - 0.5);
        const keep = new Uint8Array([1, 0, 1, 1, 0]);
        const scale = 1 / Math.sqrt(dh);
        const out = new Float32Array(nq * dh);
        a.expect(attention(out, q, k, v, nq, nk, dh, { scale, keep })).toBe(out);
        a.expect(out).toBeAllClose(refAttention(q, k, v, nq, nk, dh, scale, keep), 1e-4, 1e-4);

        const outZero = new Float32Array(nq * dh).fill(7);
        attention(outZero, q, k, v, nq, nk, dh, { get keep() { return new Uint8Array(nk); } });
        a.expect(outZero.every((x) => x === 0)).toBe(true);

        const ldq = 6, ldk = 5, ldv = 7, ldo = 6;
        const qp = new Float32Array(nq * ldq).fill(99);
        const kp = new Float32Array(nk * ldk).fill(99);
        const vp = new Float32Array(nk * ldv).fill(99);
        const op = new Float32Array(nq * ldo).fill(77);
        for (let i = 0; i < nq; i++) qp.set(q.subarray(i * dh, (i + 1) * dh), i * ldq);
        for (let j = 0; j < nk; j++) {
            kp.set(k.subarray(j * dh, (j + 1) * dh), j * ldk);
            vp.set(v.subarray(j * dh, (j + 1) * dh), j * ldv);
        }
        attention(op, qp, kp, vp, nq, nk, dh, { ldq, ldk, ldv, ldo, scale: 0.25, keep });
        const refS = refAttention(q, k, v, nq, nk, dh, 0.25, keep);
        for (let i = 0; i < nq; i++) {
            a.expect(op.subarray(i * ldo, i * ldo + dh)).toBeAllClose(refS.subarray(i * dh, (i + 1) * dh), 1e-4, 1e-4);
            a.expect(op[i * ldo + dh]).toBe(77);
        }

        const nq2 = 18, nk2 = 135, dh2 = 5;
        const q2 = Float32Array.from({ length: nq2 * dh2 }, (_, i) => Math.sin(i * 0.13));
        const k2 = Float32Array.from({ length: nk2 * dh2 }, (_, i) => Math.cos(i * 0.17));
        const v2 = Float32Array.from({ length: nk2 * dh2 }, (_, i) => ((i * 7) % 11) * 0.1 - 0.5);
        const o2 = new Float32Array(nq2 * dh2);
        attention(o2, q2, k2, v2, nq2, nk2, dh2);
        a.expect(o2).toBeAllClose(refAttention(q2, k2, v2, nq2, nk2, dh2, 1 / Math.sqrt(dh2)), 1e-4, 1e-4);
    });

    t.it("rejects overlap, undersized matrices, unknown opts, detached, immutable, and SAB", (a) => {
        const q = new Float32Array(8), k = new Float32Array(8), v = new Float32Array(8), o = new Float32Array(8);
        a.expect(() => attention(o, q, k, v, 2, 2, 4, { bogus: 1 })).toThrow(TypeError);
        a.expect(() => attention(o, o, k, v, 2, 2, 4)).toThrow(RangeError);
        a.expect(() => attention(o, q, k, v, 2, 2, 4, { keep: new Uint8Array(1) })).toThrow(RangeError);
        a.expect(() => attention(new Float32Array(4), q, k, v, 2, 2, 4)).toThrow(RangeError);
        a.expect(() => attention(o, q, k, v, 2, 2, 4, { ldq: 2 })).toThrow(RangeError);
        a.expect(() => attention(o, q, k, v, 2, 2, 4, { ldk: 2 })).toThrow(RangeError);
        a.expect(() => attention(o, q, k, v, 2, 2, 4, { ldv: 2 })).toThrow(RangeError);
        a.expect(() => attention(o, q, k, v, 2, 2, 4, { ldo: 2 })).toThrow(RangeError);
        const det = new Float32Array(8);
        det.buffer.transfer();
        a.expect(() => attention(det, q, k, v, 2, 2, 4)).toThrow(TypeError);
        const imm = new Float32Array(new ArrayBuffer(32).transferToImmutable());
        a.expect(() => attention(imm, q, k, v, 2, 2, 4)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(32);
        a.expect(() => attention(new Float32Array(sab), q, k, v, 2, 2, 4)).toThrow(TypeError);
    });
});

m.run();

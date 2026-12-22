// covers: contract dyna:simd.hammingPopcnt dyna:simd.fwht dyna:simd.fsqQuantize dyna:simd.sparseDot dyna:simd.sparseBlockMaxDot dyna:simd.fastScanAdc4 dyna:simd.u8Hamming -- AI SIMD kernel contracts
import {
    hammingPopcnt,
    fwht,
    fsqQuantize,
    sparseDot,
    sparseBlockMaxDot,
    fastScanAdc4,
    u8Hamming,
} from "dyna:simd";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:simd-ai");

function refPopcntByte(x) {
    let c = 0;
    while (x) {
        c += x & 1;
        x >>= 1;
    }
    return c;
}

function refHamming(a, b, off = 0, len = a.length - off) {
    const ba = new Uint8Array(a.buffer, a.byteOffset, a.byteLength);
    const bb = new Uint8Array(b.buffer, b.byteOffset, b.byteLength);
    const bpe = a.BYTES_PER_ELEMENT;
    let total = 0;
    for (let i = 0; i < len * bpe; i++) {
        total += refPopcntByte(ba[off * bpe + i] ^ bb[off * bpe + i]);
    }
    return total;
}

function refFwht(src, signs = null, normalize = true) {
    const x = Float32Array.from(src);
    const n = x.length;
    if (signs) {
        for (let i = 0; i < n; i++) x[i] = Math.fround(x[i] * signs[i]);
    }
    for (let h = 1; h < n; h <<= 1) {
        for (let i = 0; i < n; i += h << 1) {
            for (let j = 0; j < h; j++) {
                const u = x[i + j];
                const v = x[i + j + h];
                x[i + j] = Math.fround(u + v);
                x[i + j + h] = Math.fround(u - v);
            }
        }
    }
    if (normalize && n > 1) {
        const s = Math.fround(1 / Math.sqrt(n));
        for (let i = 0; i < n; i++) x[i] = Math.fround(x[i] * s);
    }
    return x;
}

function packFastScan(rawCodes, nSub, nVecs) {
    const nBlocks = Math.ceil(nVecs / 32);
    const out = new Uint8Array(nBlocks * nSub * 16);
    for (let blk = 0; blk < nBlocks; blk++) {
        for (let s = 0; s < nSub; s++) {
            for (let k = 0; k < 16; k++) {
                const vLo = blk * 32 + k;
                const vHi = blk * 32 + 16 + k;
                const cLo = vLo < nVecs ? rawCodes[vLo * nSub + s] & 0x0f : 0;
                const cHi = vHi < nVecs ? rawCodes[vHi * nSub + s] & 0x0f : 0;
                out[(blk * nSub + s) * 16 + k] = cLo | (cHi << 4);
            }
        }
    }
    return out;
}

function immutableCopy(ta) {
    const ab = new ArrayBuffer(ta.byteLength);
    new Uint8Array(ab).set(new Uint8Array(ta.buffer, ta.byteOffset, ta.byteLength));
    const imm = ab.transferToImmutable();
    const Ctor = ta.constructor;
    return new Ctor(imm);
}

m.fn("hammingPopcnt", (t) => {
    t.it("matches reference across byte/word sizes, windows, and u8Hamming", (a) => {
        for (const n of [0, 1, 7, 8, 15, 16, 31, 32, 63, 64, 129, 4097, 70001]) {
            const x = new Uint8Array(n);
            const y = new Uint8Array(n);
            for (let i = 0; i < n; i++) {
                x[i] = (i * 73 + 19) & 0xff;
                y[i] = (i * 37 + 91) & 0xff;
            }
            const ref = refHamming(x, y);
            a.expect(hammingPopcnt(x, y)).toBe(ref);
            a.expect(u8Hamming(x, y)).toBe(ref);
            if (n > 5) {
                a.expect(hammingPopcnt(x, y, 3, n - 5)).toBe(refHamming(x, y, 3, n - 5));
            }
        }
        const u32a = new Uint32Array([0, 0xffffffff, 0x12345678, 0xa5a5a5a5, 0xdeadbeef]);
        const u32b = new Uint32Array([0xffffffff, 0, 0x87654321, 0x5a5a5a5a, 0xdeadbeef]);
        a.expect(hammingPopcnt(u32a, u32b)).toBe(refHamming(u32a, u32b));
        a.expect(hammingPopcnt(u32a, u32b, 1, 3)).toBe(refHamming(u32a, u32b, 1, 3));
        a.expect(hammingPopcnt(new Uint32Array(0), new Uint32Array(0))).toBe(0);
        const u8c = new Uint8ClampedArray([0x0f, 0xf0]);
        a.expect(hammingPopcnt(u8c, new Uint8Array([0xff, 0x00]))).toBe(8);
    });

    t.it("rejects mismatched kinds, lengths, SAB, bad windows, and non-integer args", (a) => {
        const u8 = new Uint8Array(8);
        const u32 = new Uint32Array(2);
        a.expect(() => hammingPopcnt(u8, u32)).toThrow(TypeError);
        a.expect(() => hammingPopcnt(u8, new Uint8Array(7))).toThrow(RangeError);
        a.expect(() => hammingPopcnt(u8, u8, 5, 4)).toThrow(RangeError);
        a.expect(() => hammingPopcnt(u8, u8, -1, 1)).toThrow(RangeError);
        a.expect(() => hammingPopcnt(u8, u8, 0, 1.5)).toThrow(RangeError);
        a.expect(() => hammingPopcnt(new Float32Array(4), new Float32Array(4))).toThrow(TypeError);
        a.expect(() => hammingPopcnt(u8)).toThrow(TypeError);
        a.expect(() => hammingPopcnt(u8, u8, 0)).toThrow(TypeError);
        a.expect(() => hammingPopcnt(u8, u8, 0, 1, 2)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(8);
        a.expect(() => hammingPopcnt(new Uint8Array(sab), u8)).toThrow(TypeError);
        const d = new Uint8Array(8);
        d.buffer.transfer();
        a.expect(() => hammingPopcnt(d, u8)).toThrow(TypeError);
    });
});

m.fn("fwht", (t) => {
    t.it("matches reference butterfly, supports signs/normalize, and is self-inverse", (a) => {
        for (const n of [1, 2, 4, 8, 16, 64, 256]) {
            const orig = new Float32Array(n);
            const signs = new Float32Array(n);
            for (let i = 0; i < n; i++) {
                orig[i] = ((i * 13) % 11) - 5;
                signs[i] = (i * 7 + 1) & 1 ? 1 : -1;
            }
            const x1 = Float32Array.from(orig);
            const ret = fwht(x1);
            a.expect(ret).toBe(x1);
            a.expect(x1).toBeAllClose(refFwht(orig, null, true), 1e-4, 1e-4);

            fwht(x1);
            a.expect(x1).toBeAllClose(orig, 1e-4, 1e-4);

            const x2 = Float32Array.from(orig);
            fwht(x2, signs, false);
            a.expect(x2).toBeAllClose(refFwht(orig, signs, false), 1e-4, 1e-4);

            const x3 = Float32Array.from(orig);
            fwht(x3, signs, true);
            a.expect(x3).toBeAllClose(refFwht(orig, signs, true), 1e-4, 1e-4);
        }
    });

    t.it("rejects non-power-of-two, overlap, immutable buffer, SAB, and bad flags", (a) => {
        a.expect(() => fwht(new Float32Array(0))).toThrow(RangeError);
        a.expect(() => fwht(new Float32Array(3))).toThrow(RangeError);
        a.expect(() => fwht(new Float32Array(6))).toThrow(RangeError);
        const x = new Float32Array(8);
        a.expect(() => fwht(x, x)).toThrow(RangeError);
        a.expect(() => fwht(x, new Float32Array(4))).toThrow(RangeError);
        a.expect(() => fwht(x, null, 1)).toThrow(TypeError);
        a.expect(() => fwht(immutableCopy(x))).toThrow(TypeError);
        const sab = new SharedArrayBuffer(32);
        a.expect(() => fwht(new Float32Array(sab))).toThrow(TypeError);
        const ab = new ArrayBuffer(32);
        const detached = new Float32Array(ab, 0, 4);
        detached.buffer.transfer();
        a.expect(() => fwht(detached)).toThrow(TypeError);
        const xNullSigns = Float32Array.from([1, -1, 1, -1]);
        a.expect(fwht(xNullSigns, null, false)).toEqual(new Float32Array([0, 4, 0, 0]));
    });
});

m.fn("fsqQuantize", (t) => {
    t.it("quantizes vectors to exact mixed-radix codes and normalized levels", (a) => {
        const levels = new Int32Array([3, 5, 4]);
        const x = new Float32Array([
            -100, -100, -100,
            0, 0, 0,
            100, 100, 100,
            Infinity, -Infinity, 0.2,
        ]);
        const outIdx = new Int32Array(4);
        const outQ = new Float32Array(12);
        const ret = fsqQuantize(x, levels, outIdx, outQ);
        a.expect(ret).toBe(outIdx);
        a.expect(outIdx[0]).toBe(0);
        a.expect(outIdx[2]).toBe(3 * 5 * 4 - 1);
        a.expect(outQ[0]).toBe(-1);
        a.expect(outQ[1]).toBe(-1);
        a.expect(outQ[2]).toBe(-1);
        a.expect(outQ[6]).toBe(1);
        a.expect(outQ[7]).toBe(1);
        a.expect(outQ[8]).toBe(1);
        const k2 = Math.round((Math.tanh(Math.fround(0.2)) * 1.5) + 1.5);
        a.expect(outIdx[3]).toBe(2 + 0 * 3 + k2 * 15);
        a.expect(outQ[9]).toBe(1);
        a.expect(outQ[10]).toBe(-1);
        a.expect(Math.abs(outQ[11] - (k2 - 1.5) / 1.5) < 1e-6).toBe(true);

        const bigLevels = new Int32Array([2000000000]);
        const bigX = new Float32Array([0.999, 100]);
        const bigIdx = new Int32Array(2);
        fsqQuantize(bigX, bigLevels, bigIdx);
        a.expect(bigIdx[1]).toBe(1999999999);
        const expectedBig = Math.round((Math.tanh(Math.fround(0.999)) + 1) * (1999999999 * 0.5));
        a.expect(bigIdx[0]).toBe(expectedBig);

        const idxOnly = new Int32Array(4);
        fsqQuantize(x, levels, idxOnly);
        a.expect(idxOnly).toEqual(outIdx);

        a.expect(fsqQuantize(new Float32Array(0), levels, new Int32Array(0))).toHaveLength(0);
    });

    t.it("rejects NaN, bad levels, overflow product, overlap, immutable, and SAB", (a) => {
        const levels = new Int32Array([3, 4]);
        const x = new Float32Array([0.1, 0.2]);
        const outIdx = new Int32Array(1);
        const outQ = new Float32Array(2);
        a.expect(() => fsqQuantize(new Float32Array([NaN, 0]), levels, outIdx)).toThrow(RangeError);
        a.expect(() => fsqQuantize(x, new Int32Array([1, 4]), outIdx)).toThrow(RangeError);
        a.expect(() => fsqQuantize(x, new Int32Array([50000, 50000]), outIdx)).toThrow(RangeError);
        a.expect(() => fsqQuantize(x, new Int32Array(0), new Int32Array(0))).toThrow(RangeError);
        a.expect(() => fsqQuantize(new Float32Array(3), levels, outIdx)).toThrow(RangeError);
        a.expect(() => fsqQuantize(x, levels, new Int32Array(2))).toThrow(RangeError);
        a.expect(() => fsqQuantize(x, levels, outIdx, new Float32Array(1))).toThrow(RangeError);
        a.expect(() => fsqQuantize(x, levels, outIdx, x)).toThrow(RangeError);
        a.expect(() => fsqQuantize(x, levels, immutableCopy(outIdx))).toThrow(TypeError);
        a.expect(() => fsqQuantize(x, levels, outIdx, immutableCopy(outQ))).toThrow(TypeError);
        const sab = new SharedArrayBuffer(16);
        a.expect(() => fsqQuantize(x, levels, new Int32Array(sab, 0, 1))).toThrow(TypeError);
    });
});

m.fn("sparseDot", (t) => {
    t.it("computes exact inner products and handles disjoint/empty vectors", (a) => {
        const ia = new Int32Array([1, 3, 7, 10]);
        const va = new Float32Array([1.5, -2.0, 4.0, 0.5]);
        const ib = new Int32Array([2, 3, 7, 12]);
        const vb = new Float32Array([9.0, 3.0, 2.5, 8.0]);
        a.expect(sparseDot(ia, va, ib, vb)).toBe(4.0);
        a.expect(sparseDot(new Int32Array([0]), new Float32Array([2]), new Int32Array([1]), new Float32Array([3]))).toBe(0);
        a.expect(sparseDot(new Int32Array(0), new Float32Array(0), ib, vb)).toBe(0);
    });

    t.it("rejects unsorted, duplicate, negative indices, length mismatch, and SAB", (a) => {
        const v2 = new Float32Array([1, 2]);
        a.expect(() => sparseDot(new Int32Array([3, 1]), v2, new Int32Array([1, 3]), v2)).toThrow(RangeError);
        a.expect(() => sparseDot(new Int32Array([2, 2]), v2, new Int32Array([1, 3]), v2)).toThrow(RangeError);
        a.expect(() => sparseDot(new Int32Array([-1, 2]), v2, new Int32Array([1, 3]), v2)).toThrow(RangeError);
        a.expect(() => sparseDot(new Int32Array([1]), v2, new Int32Array([1, 3]), v2)).toThrow(RangeError);
        const sab = new SharedArrayBuffer(8);
        a.expect(() => sparseDot(new Int32Array(sab), v2, new Int32Array([1, 3]), v2)).toThrow(TypeError);
    });
});

m.fn("sparseBlockMaxDot", (t) => {
    t.it("upper-bounds matching terms and skips non-positive query weights", (a) => {
        const qi = new Int32Array([1, 4, 8, 9]);
        const qv = new Float32Array([2.0, -3.0, 0.0, 1.5]);
        const di = new Int32Array([1, 4, 8, 9]);
        const dm = new Float32Array([5.0, 10.0, 7.0, 4.0]);
        a.expect(sparseBlockMaxDot(qi, qv, di, dm)).toBe(16.0);
        a.expect(sparseBlockMaxDot(qi, qv, new Int32Array(0), new Float32Array(0))).toBe(0);
    });

    t.it("rejects unsorted/duplicate/negative indices and mismatches", (a) => {
        const v2 = new Float32Array([1, 2]);
        a.expect(() => sparseBlockMaxDot(new Int32Array([2, 1]), v2, new Int32Array([1, 2]), v2)).toThrow(RangeError);
        a.expect(() => sparseBlockMaxDot(new Int32Array([1, 1]), v2, new Int32Array([1, 2]), v2)).toThrow(RangeError);
        a.expect(() => sparseBlockMaxDot(new Int32Array([1, 2]), v2, new Int32Array([-5, 2]), v2)).toThrow(RangeError);
    });
});

m.fn("fastScanAdc4", (t) => {
    t.it("matches exact scalar LUT accumulation for aligned and tail vector counts", (a) => {
        for (const [nSub, nVecs] of [[1, 0], [1, 1], [4, 17], [8, 32], [16, 33], [32, 65], [257, 32], [257, 33]]) {
            const lut = new Uint8Array(nSub * 16);
            for (let i = 0; i < lut.length; i++) lut[i] = nSub === 257 ? 255 : (i * 29 + 7) & 0xff;
            const raw = new Uint8Array(nVecs * nSub);
            for (let i = 0; i < raw.length; i++) raw[i] = (i * 11 + 3) & 0x0f;
            const packed = packFastScan(raw, nSub, nVecs);
            const out = new Uint16Array(nVecs + 3).fill(0x5555);
            const ret = fastScanAdc4(out, lut, packed, nSub, nVecs);
            a.expect(ret).toBe(out);
            for (let v = 0; v < nVecs; v++) {
                let sum = 0;
                for (let s = 0; s < nSub; s++) {
                    sum += lut[s * 16 + raw[v * nSub + s]];
                }
                a.expect(out[v]).toBe(sum);
            }
            for (let v = nVecs; v < nVecs + 3; v++) {
                a.expect(out[v]).toBe(0x5555);
            }
        }
    });

    t.it("rejects out-of-range nSub, undersized buffers, overlap, immutable, and SAB", (a) => {
        const lut = new Uint8Array(16);
        const codes = new Uint8Array(16);
        const out = new Uint16Array(32);
        a.expect(() => fastScanAdc4(out, lut, codes, 0, 1)).toThrow(RangeError);
        a.expect(() => fastScanAdc4(out, new Uint8Array(258 * 16), new Uint8Array(258 * 16), 258, 1)).toThrow(RangeError);
        a.expect(() => fastScanAdc4(out, new Uint8Array(15), codes, 1, 1)).toThrow(RangeError);
        a.expect(() => fastScanAdc4(out, lut, new Uint8Array(15), 1, 1)).toThrow(RangeError);
        a.expect(() => fastScanAdc4(new Uint16Array(4), lut, codes, 1, 5)).toThrow(RangeError);
        const shared = new ArrayBuffer(64);
        a.expect(() => fastScanAdc4(new Uint16Array(shared, 0, 32), new Uint8Array(shared, 0, 16), codes, 1, 1)).toThrow(RangeError);
        a.expect(() => fastScanAdc4(immutableCopy(out), lut, codes, 1, 1)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(64);
        a.expect(() => fastScanAdc4(new Uint16Array(sab, 0, 32), lut, codes, 1, 1)).toThrow(TypeError);
    });
});

m.run();

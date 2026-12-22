// covers: contract dyna:simd.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as S from "dyna:simd";

const t = suite("simd-typed-special-parametric");
const tr = createTracker("simd-special");

t.test("f64, i32, prefix scans, gather/scatter/spmv", (a) => {
    const rng = makeRng(9851);
    const iters = sanScale(60, 25);

    for (let i = 0; i < iters; i++) {
        const n = 4 + rng.int(20);
        const fA = new Float64Array(n);
        const fB = new Float64Array(n);
        const iA = new Int32Array(n);
        const iB = new Int32Array(n);
        for (let j = 0; j < n; j++) {
            fA[j] = rng.float() * 20 - 10;
            fB[j] = rng.float() * 20 - 10;
            iA[j] = rng.int(200) - 100;
            iB[j] = rng.int(200) - 100;
        }

        let fs = 0;
        let fd = 0;
        let is = 0;
        let id = 0;
        for (let j = 0; j < n; j++) {
            fs += fA[j];
            fd += fA[j] * fB[j];
            is += iA[j];
            id += iA[j] * iB[j];
        }
        a.near(S.f64Sum(fA), fs, 1e-9);
        a.near(S.f64Dot(fA, fB), fd, 1e-8);
        a.eq(S.f64Max(fA), Math.max(...fA));
        a.eq(S.f64Min(fA), Math.min(...fA));
        a.near(S.f64Mean(fA), fs / n, 1e-9);
        a.ok(S.f64Variance(fA) >= 0);

        const fSc = new Float64Array(fA);
        S.f64Scale(fSc, 2);
        a.eq(fSc[0], fA[0] * 2);
        const fAx = new Float64Array(fB);
        S.f64Axpy(fAx, -1.5, fA);
        a.near(fAx[0], fB[0] - 1.5 * fA[0], 1e-12);

        a.eq(S.i32Sum(iA), is);
        a.eq(S.i32Min(iA), Math.min(...iA));
        a.eq(S.i32Max(iA), Math.max(...iA));
        a.eq(S.i32Dot(iA, iB), id);
        a.near(S.i32Mean(iA), is / n, 1e-12);
        const iOut = new Int32Array(n);
        S.i32Add(iOut, iA, iB);
        a.eq(iOut[0], (iA[0] + iB[0]) | 0);
        S.i32Mul(iOut, iA, iB);
        a.eq(iOut[0], Math.imul(iA[0], iB[0]));
        const iSc = new Int32Array(iA);
        S.i32Scale(iSc, 3);
        a.eq(iSc[0], Math.imul(iA[0], 3));

        const csI = new Int32Array(iA);
        S.cumsum(csI);
        a.eq(csI[n - 1], is);
        const csF64 = new Float64Array(fA);
        S.cumsum(csF64);
        a.near(csF64[n - 1], fs, 1e-9);
        const csF32 = new Float32Array(fA);
        S.cumsum(csF32);
        a.near(csF32[n - 1], fs, 1e-2);

        const cmI = new Int32Array(iA);
        S.cummax(cmI);
        a.eq(cmI[n - 1], Math.max(...iA));
        const cmF = new Float32Array(fA);
        S.cummax(cmF);
        a.near(cmF[n - 1], Math.max(...fA), 1e-5);
        tr.hitN("random", 6, "f64/i32/scan");
    }

    const src32 = new Float32Array([10, 20, 30, 40]);
    const src64 = new Float64Array([10, 20, 30, 40]);
    const idx = new Int32Array([3, 1, 1, 0]);
    const g32 = new Float32Array(4);
    const g64 = new Float64Array(4);
    S.gather(g32, src32, idx);
    S.f64Gather(g64, src64, idx);
    a.deep(Array.from(g32), [40, 20, 20, 10]);
    a.deep(Array.from(g64), [40, 20, 20, 10]);

    const dst32 = new Float32Array(4);
    const dst64 = new Float64Array(4);
    S.scatterAdd(dst32, idx, new Float32Array([1, 2, 3, 4]));
    S.f64ScatterAdd(dst64, idx, new Float64Array([1, 2, 3, 4]));
    a.deep(Array.from(dst32), [4, 5, 0, 1]);
    a.deep(Array.from(dst64), [4, 5, 0, 1]);

    const ga32 = new Float32Array([1, 1, 1, 1]);
    const ga64 = new Float64Array([1, 1, 1, 1]);
    S.gatherAdd(ga32, src32, idx);
    S.f64GatherAdd(ga64, src64, idx);
    a.deep(Array.from(ga32), [41, 21, 21, 11]);
    a.deep(Array.from(ga64), [41, 21, 21, 11]);

    const spY32 = new Float32Array(2);
    const spY64 = new Float64Array(2);
    const spCols = new Int32Array([0, 2, 1]);
    const spRp = new Int32Array([0, 2, 3]);
    S.spmv(spY32, new Float32Array([2, 3, 4]), spCols, spRp, new Float32Array([5, 6, 7]));
    S.f64Spmv(spY64, new Float64Array([2, 3, 4]), spCols, spRp, new Float64Array([5, 6, 7]));
    a.deep(Array.from(spY32), [31, 24]);
    a.deep(Array.from(spY64), [31, 24]);
    tr.hitN("roundtrip", 30, "gather/scatter/spmv");
});

t.test("u8 vision kernels, fwht, fsqQuantize, sparseDot, fastScanAdc4, lutGemm, tokenMerge", (a) => {
    const rng = makeRng(9852);
    const u1 = new Uint8Array([10, 20, 30, 40, 50, 60, 70, 80, 90]);
    const u2 = new Uint8Array([12, 18, 30, 45, 50, 55, 70, 82, 91]);
    a.eq(S.u8Sad(u1, u2), 17);
    a.eq(S.u8Ssd(u1, u2), 4 + 4 + 0 + 25 + 0 + 25 + 0 + 4 + 1);
    a.ok(S.u8Hamming(u1, u2) > 0);
    a.eq(S.hammingPopcnt(u1, u2), S.u8Hamming(u1, u2));
    a.eq(S.hammingPopcnt(new Uint32Array([0xFF]), new Uint32Array([0x0F])), 4);

    const sat = new Float64Array(16);
    S.summedArea2D(sat, u1, 3, 3);
    a.eq(sat[15], 450);
    const satSq = new Float64Array(16);
    S.summedAreaSq2D(satSq, u1, 3, 3);
    a.eq(satSq[15], 100 + 400 + 900 + 1600 + 2500 + 3600 + 4900 + 6400 + 8100);

    const c3Out = new Float32Array(9);
    const idK = new Float32Array([0, 0, 0, 0, 1, 0, 0, 0, 0]);
    S.conv2d3x3(c3Out, u1, 3, 3, idK);
    a.deep(Array.from(c3Out), Array.from(u1));

    const sepOut = new Float32Array(9);
    S.separableConv2d(sepOut, u1, 3, 3, new Float32Array([0, 1, 0]), new Float32Array([0, 1, 0]));
    a.deep(Array.from(sepOut), Array.from(u1));

    const fConv = new Float32Array(9);
    S.u8ToF32(fConv, u1, 0.5, 1);
    a.near(fConv[0], 6, 1e-6);
    const uBack = new Uint8Array(9);
    S.f32ToU8(uBack, fConv, 2, -2);
    a.deep(Array.from(uBack), Array.from(u1));

    const lut = new Uint8Array(256);
    for (let i = 0; i < 256; i++) lut[i] = 255 - i;
    const uInv = new Uint8Array(9);
    S.lutU8(uInv, u1, lut);
    a.eq(uInv[0], 245);

    const hist = new Uint32Array(256);
    S.u8Histogram(hist, u1);
    a.eq(hist[10], 1);
    a.deep(S.u8MinMax(u1), [10, 90]);
    const [um, us] = S.u8MeanStd(u1);
    a.near(um, 50, 1e-9);
    a.ok(us > 0);

    for (let it = 0; it < sanScale(40, 15); it++) {
        const x = new Float32Array(8);
        for (let j = 0; j < 8; j++) x[j] = rng.float() * 2 - 1;
        const orig = new Float32Array(x);
        S.fwht(x, null, true);
        S.fwht(x, null, true);
        for (let j = 0; j < 8; j++) a.near(x[j], orig[j], 1e-4);

        const qIdx = new Int32Array(2);
        const qVal = new Float32Array(4);
        S.fsqQuantize(orig.subarray(0, 4), new Int32Array([3, 5]), qIdx, qVal);
        a.ok(qIdx[0] >= 0 && qIdx[0] < 15);
        tr.hitN("random", 3, "fwht/fsq");
    }

    a.near(S.sparseDot(new Int32Array([0, 2, 5]), new Float32Array([1, 2, 3]), new Int32Array([1, 2, 5]), new Float32Array([4, 5, 6])), 28, 1e-12);
    a.near(S.sparseBlockMaxDot(new Int32Array([0, 2, 5]), new Float32Array([1, -2, 3]), new Int32Array([0, 2, 5]), new Float32Array([4, 5, 6])), 22, 1e-12);

    const lut4 = new Uint8Array(16);
    for (let i = 0; i < 16; i++) lut4[i] = i;
    const codes = new Uint8Array(16);
    for (let i = 0; i < 16; i++) codes[i] = (i & 0x0F) | (((15 - i) & 0x0F) << 4);
    const adcOut = new Uint16Array(32);
    S.fastScanAdc4(adcOut, lut4, codes, 1, 32);
    a.eq(adcOut[0], 0);
    a.eq(adcOut[15], 15);
    a.eq(adcOut[16], 15);
    a.eq(adcOut[31], 0);

    const act = new Float32Array([1, 2, 3, 4, 5, 6, 7, 8]);
    const wTern = new Uint8Array([0x15, 0x26]);
    const lgOut = new Float32Array(1);
    S.lutGemm(lgOut, wTern, act, 1, 1, 8, 2, new Float32Array([1]));
    a.ok(Number.isFinite(lgOut[0]));

    const wBin = new Uint8Array([0xFF]);
    S.lutGemm(lgOut, wBin, act, 1, 1, 8, 1, new Float32Array([1]));
    a.near(lgOut[0], 36, 1e-4);

    const wInt4 = new Uint8Array([0x11, 0x11, 0x11, 0x11]);
    S.lutGemm(lgOut, wInt4, act, 1, 1, 8, 4, new Float32Array([1]));
    a.ok(Number.isFinite(lgOut[0]));

    const toks = new Float32Array([1, 0, 0.99, 0.01, 0, 1, 0.01, 0.99]);
    const mOut = new Float32Array(3 * 2);
    const mSz = new Float32Array(3);
    S.tokenMerge(mOut, toks, 4, 2, 1, new Float32Array([1, 1, 1, 1]), mSz);
    a.eq(mSz.reduce((acc, v) => acc + v, 0), 4);
    tr.hitN("roundtrip", 30, "u8/adc/lutGemm/tome");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

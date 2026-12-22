// covers: contract dyna:nn.maxPool2d dyna:nn.avgPool2d -- shared 2D pooling contract and validation
import { maxPool2d, avgPool2d } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-pool2d");

m.fn("maxPool2d/avgPool2d", (t) => {
    t.it("computes exact maxPool2d and avgPool2d (with/without countIncludePad) and propagates NaN in max", (a) => {
        const x = new Float32Array([
            1, 2, 3,
            4, 5, 6,
            7, 8, 9,
        ]);
        const oMax = new Float32Array(4);
        a.expect(maxPool2d(oMax, x, { c: 1, hIn: 3, wIn: 3, kh: 2, kw: 2, sh: 1, sw: 1 })).toBe(oMax);
        a.expect(Array.from(oMax)).toEqual([5, 6, 8, 9]);

        const xNan = Float32Array.from(x);
        xNan[0] = NaN;
        maxPool2d(oMax, xNan, { c: 1, hIn: 3, wIn: 3, kh: 2, kw: 2, sh: 1, sw: 1 });
        a.expect(Number.isNaN(oMax[0])).toBe(true);
        a.expect(oMax[1]).toBe(6);

        const oAvgExcl = new Float32Array(4);
        a.expect(avgPool2d(oAvgExcl, x, { c: 1, hIn: 3, wIn: 3, kh: 2, kw: 2, sh: 2, sw: 2, ph: 1, pw: 1, countIncludePad: false })).toBe(oAvgExcl);
        a.expect(oAvgExcl).toBeAllClose(new Float32Array([1, 2.5, 5.5, 7]), 1e-6, 1e-6);

        const oAvgIncl = new Float32Array(4);
        avgPool2d(oAvgIncl, x, { c: 1, hIn: 3, wIn: 3, kh: 2, kw: 2, sh: 2, sw: 2, ph: 1, pw: 1, countIncludePad: true });
        a.expect(oAvgIncl).toBeAllClose(new Float32Array([0.25, 1.25, 2.75, 7]), 1e-6, 1e-6);
    });

    t.it("rejects bad options, overlap, detached, immutable, and SAB", (a) => {
        const x = new Float32Array(9), o = new Float32Array(4);
        a.expect(() => maxPool2d(o, x, { c: 1, hIn: 3, wIn: 3, kh: 2, kw: 2, countIncludePad: true })).toThrow(TypeError);
        a.expect(() => avgPool2d(o, x, { c: 1, hIn: 3, wIn: 3, kh: 2, kw: 2, sh: 1, sw: 1, countIncludePad: 1 })).toThrow(TypeError);
        a.expect(() => maxPool2d(x.subarray(0, 4), x, { c: 1, hIn: 3, wIn: 3, kh: 2, kw: 2, sh: 1, sw: 1 })).toThrow(RangeError);
        const det = new Float32Array(4); det.buffer.transfer();
        a.expect(() => maxPool2d(det, x, { c: 1, hIn: 3, wIn: 3, kh: 2, kw: 2, sh: 1, sw: 1 })).toThrow(TypeError);
        const imm = new Float32Array(new ArrayBuffer(16).transferToImmutable());
        a.expect(() => avgPool2d(imm, x, { c: 1, hIn: 3, wIn: 3, kh: 2, kw: 2, sh: 1, sw: 1 })).toThrow(TypeError);
        const sab = new SharedArrayBuffer(16);
        a.expect(() => avgPool2d(new Float32Array(sab), x, { c: 1, hIn: 3, wIn: 3, kh: 2, kw: 2, sh: 1, sw: 1 })).toThrow(TypeError);
    });
});

m.run();

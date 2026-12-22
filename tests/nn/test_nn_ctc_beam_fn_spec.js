// covers: contract dyna:nn.ctcBeamDecode -- CTC prefix beam search accuracy and rejections
import { ctcBeamDecode } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-ctc-beam");

m.fn("ctcBeamDecode", (t) => {
    t.it("merges equivalent alignments, handles blank-separated repeats, custom blank, large vocab pruning, and NaN rows", (a) => {
        const p = Math.log(0.5);
        const lp = new Float32Array([p, p, -Infinity, p, p, -Infinity]);
        const r = ctcBeamDecode(lp, 2, 3);
        a.expect(Array.from(r.ids)).toEqual([1]);
        a.expect(Math.abs(Math.exp(r.score) - 0.75) < 1e-5).toBe(true);

        // Repeat separated by custom blank=2: [1, 2(blank), 1] -> [1, 1]
        const lp2 = new Float32Array([
            -10, 0, -10,
            -10, -10, 0,
            -10, 0, -10,
        ]);
        const r2 = ctcBeamDecode(lp2, 3, 3, { blank: 2, beamWidth: 4 });
        a.expect(Array.from(r2.ids)).toEqual([1, 1]);

        // Large vocab (> 64) triggers top-K candidate pruning
        const V = 80;
        const big = new Float32Array(2 * V).fill(-10);
        big[17] = -0.1;
        big[V + 42] = -0.1;
        const rBig = ctcBeamDecode(big, 2, V, { blank: 0, beamWidth: 4 });
        a.expect(Array.from(rBig.ids)).toEqual([17, 42]);

        // Row with NaN is skipped; empty steps returns empty ids
        const nanRow = new Float32Array([NaN, 0, 0]);
        a.expect(Array.from(ctcBeamDecode(nanRow, 1, 3).ids)).toEqual([]);
        const emp = ctcBeamDecode(new Float32Array(0), 0, 3);
        a.expect(Array.from(emp.ids)).toEqual([]);
        a.expect(emp.score).toBe(0);

        // Huge steps with vocab=0 must not attempt 8 GiB allocation
        const empHuge = ctcBeamDecode(new Float32Array(0), 2147483647, 0);
        a.expect(Array.from(empHuge.ids)).toEqual([]);
        a.expect(empHuge.score).toBe(0);

        // Force hash-table rehash (> 32 prefixes) with wide beamWidth=40
        const rh = new Float32Array(4 * 12).fill(-2.0);
        for (let st = 0; st < 4; st++) rh[st * 12 + st + 1] = -0.5;
        const rhRes = ctcBeamDecode(rh, 4, 12, { blank: 0, beamWidth: 40 });
        a.expect(Array.from(rhRes.ids)).toEqual([1, 2, 3, 4]);
    });

    t.it("rejects bad beamWidth, blank, length mismatch, strict options, and SAB/detached inputs", (a) => {
        const lp = new Float32Array(6);
        a.expect(() => ctcBeamDecode()).toThrow(/expected/i);
        a.expect(() => ctcBeamDecode(lp, 2, 3, { beamWidth: 0 })).toThrow(RangeError);
        a.expect(() => ctcBeamDecode(lp, 2, 3, { beamWidth: 65 })).toThrow(RangeError);
        a.expect(() => ctcBeamDecode(lp, 2, 3, { blank: null })).toThrow(TypeError);
        a.expect(() => ctcBeamDecode(lp, 2, 3, { beamWidth: null })).toThrow(TypeError);
        a.expect(() => ctcBeamDecode(lp, 2, 3, { blank: 3 })).toThrow(/blank/i);
        a.expect(() => ctcBeamDecode(lp, 2, 3, { bogus: 1 })).toThrow(/unknown option/i);
        a.expect(() => ctcBeamDecode(new Float32Array(4), 2, 3)).toThrow(/mismatch/i);
        const sab = new SharedArrayBuffer(24);
        a.expect(() => ctcBeamDecode(new Float32Array(sab), 2, 3)).toThrow(TypeError);
        const det = new Float32Array(6);
        det.buffer.transfer();
        a.expect(() => ctcBeamDecode(det, 2, 3)).toThrow(TypeError);
    });
});

m.run();

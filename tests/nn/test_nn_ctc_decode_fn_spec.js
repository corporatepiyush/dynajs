// covers: contract dyna:nn.ctcGreedyDecode -- CTC greedy decode, multi-grow, NaN, and validation
import { ctcGreedyDecode } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-ctc-decode");

m.fn("ctcGreedyDecode", (t) => {
    t.it("collapses repeats, removes blank, handles NaN rows/leading NaN, and multi-grow boundaries", (a) => {
        const probs = new Float32Array([
            0.9, 0.0, 0.1, 0.0,
            0.1, 0.8, 0.0, 0.1,
            0.0, 0.9, 0.0, 0.1,
            0.7, 0.1, 0.1, 0.1,
            0.1, 0.7, 0.1, 0.1,
            0.1, 0.1, 0.7, 0.1,
            0.0, 0.0, 0.8, 0.2,
        ]);
        a.expect(Array.from(ctcGreedyDecode(probs, 7, 4))).toEqual([1, 1, 2]);
        a.expect(Array.from(ctcGreedyDecode(probs, 7, 4, null))).toEqual([1, 1, 2]);
        a.expect(Array.from(ctcGreedyDecode(probs, 7, 4, { blank: 1 }))).toEqual([0, 0, 2]);
        a.expect(Array.from(ctcGreedyDecode(new Float32Array(0), 0, 4))).toEqual([]);

        const nanLead = new Float32Array([NaN, 0.5, 0.1]);
        a.expect(Array.from(ctcGreedyDecode(nanLead, 1, 3))).toEqual([1]);

        const nanRow = new Float32Array([0.1, 0.9, 0.0, NaN, NaN, NaN, 0.1, 0.8, 0.1]);
        a.expect(Array.from(ctcGreedyDecode(nanRow, 3, 3))).toEqual([1, 1]);

        for (const steps of [256, 257, 600]) {
            const alt = new Float32Array(steps * 3);
            const want = [];
            for (let ti = 0; ti < steps; ti++) {
                const cls = (ti % 2) + 1;
                alt[ti * 3 + cls] = 1;
                want.push(cls);
            }
            a.expect(Array.from(ctcGreedyDecode(alt, steps, 3))).toEqual(want);
        }
    });

    t.it("rejects out-of-range blank, bad opts/types/dims, detached, and SAB", (a) => {
        const p = new Float32Array(8);
        a.expect(() => ctcGreedyDecode(p, 2, 4, { blank: 4 })).toThrow(RangeError);
        a.expect(() => ctcGreedyDecode(p, 2, 4, { blank: -1 })).toThrow(RangeError);
        a.expect(() => ctcGreedyDecode(p, 2, 4, { blank: 1.5 })).toThrow(RangeError);
        a.expect(() => ctcGreedyDecode(p, 2, 4, { bogus: 1 })).toThrow(TypeError);
        a.expect(() => ctcGreedyDecode(p, 2, 4, "str")).toThrow(TypeError);
        a.expect(() => ctcGreedyDecode(p, -1, 4)).toThrow(RangeError);
        a.expect(() => ctcGreedyDecode(p, 2, 0)).toThrow(RangeError);
        a.expect(() => ctcGreedyDecode(p, 3, 4)).toThrow(RangeError);
        a.expect(() => ctcGreedyDecode(new Float64Array(8), 2, 4)).toThrow(TypeError);
        const det = new Float32Array(8); det.buffer.transfer();
        a.expect(() => ctcGreedyDecode(det, 2, 4)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(32);
        a.expect(() => ctcGreedyDecode(new Float32Array(sab), 2, 4)).toThrow(TypeError);
    });
});

m.run();

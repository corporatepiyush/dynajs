// covers: contract dyna:vec.rrf -- RRF fusion, hash-grow differential, BigInt/TypedArray, and validation
import { rrf } from "dyna:vec";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:vec-rrf");

m.fn("rrf", (t) => {
    t.it("fuses ranked lists with dedup, valid BigInts, weights, limit, tie-breaks, and forced hash growth", (a) => {
        const maxU64 = (1n << 64n) - 1n;
        const res = rrf([
            new BigUint64Array([10n, maxU64, 10n]),
            new Uint32Array([99, 20, 10, 99]).subarray(1, 3),
            [maxU64, 30, 0n, 1n << 63n],
        ], { k: 60 });
        a.expect(res.ids.length).toBe(6);
        a.expect(res.ids[0]).toBe(10n);
        a.expect(Math.abs(res.scores[0] - (1 / 61 + 1 / 62)) < 1e-12).toBe(true);
        a.expect(res.ids[1]).toBe(maxU64);

        const lim = rrf([[5, 2], [2, 5]], { limit: 1 });
        a.expect(lim.ids.length).toBe(1);
        a.expect(lim.ids[0]).toBe(2n);
        a.expect(rrf([[2, 5], [5, 2]], { limit: 1 }).ids[0]).toBe(2n);
        a.expect(Array.from(rrf([[9, 5, 2], [5, 2, 9], [2, 9, 5]]).ids)).toEqual([2n, 5n, 9n]);

        const wt = rrf([[1, 2], [2, 1]], { weights: [3, 1], k: 1 });
        a.expect(wt.ids[0]).toBe(1n);
        a.expect(Math.abs(wt.scores[0] - (3 / 2 + 1 / 3)) < 1e-12).toBe(true);
        const w0 = rrf([[1, 2]], { weights: [0], k: 60 });
        a.expect(w0.ids.length).toBe(2);
        a.expect(w0.scores[0]).toBe(0);

        /* Differential vs JS Map oracle forcing multiple rrf_grow doublings (unique > max_len * 2) */
        const oracle = new Map();
        const glists = [];
        for (let l = 0; l < 10; l++) {
            const arr = [];
            const seen = new Set();
            for (let r = 0; r < 25; r++) {
                const id = ((l * 19 + r * 7) % 210);
                arr.push(id);
                if (!seen.has(id)) {
                    seen.add(id);
                    const key = BigInt(id);
                    oracle.set(key, (oracle.get(key) || 0) + 1 / (60 + r + 1));
                }
            }
            glists.push(arr);
        }
        const want = Array.from(oracle.entries()).sort((x, y) => (y[1] - x[1]) || (x[0] < y[0] ? -1 : 1));
        const got = rrf(glists, { k: 60, limit: 0 });
        a.expect(got.ids.length).toBe(want.length);
        for (let i = 0; i < want.length; i++) {
            a.expect(got.ids[i]).toBe(want[i][0]);
            a.expect(Math.abs(got.scores[i] - want[i][1]) < 1e-12).toBe(true);
        }
        a.expect(rrf([[], []]).ids.length).toBe(0);
        a.expect(rrf([]).ids.length).toBe(0);
        a.expect(rrf([new Uint32Array(0), new BigUint64Array(0)]).ids.length).toBe(0);
        a.expect(rrf([[1, 2]], { limit: 99 }).ids.length).toBe(2);
    });

    t.it("rejects bad IDs, sparse arrays, bad weights/k/limit, detached/SAB BigUint64Array, and proto poisoning", (a) => {
        a.expect(() => rrf([new Float64Array([1])])).toThrow(TypeError);
        a.expect(() => rrf([new BigInt64Array([1n])])).toThrow(TypeError);
        for (const bad of [-1n, 1n << 64n, -1, 1.5, NaN, Infinity, 2 ** 53])
            a.expect(() => rrf([[bad]])).toThrow(RangeError);
        for (const bad of ["1", {}, null, undefined])
            a.expect(() => rrf([[bad]])).toThrow(TypeError);
        const sparse = []; sparse.length = 2; sparse[0] = 1;
        a.expect(() => rrf([sparse])).toThrow(TypeError);
        a.expect(() => rrf([[1]], { weights: [-1] })).toThrow(RangeError);
        a.expect(() => rrf([[1]], { weights: [NaN] })).toThrow(RangeError);
        a.expect(() => rrf([[1]], { weights: ["1"] })).toThrow(TypeError);
        a.expect(() => rrf([[1]], { k: 0 })).toThrow(RangeError);
        a.expect(() => rrf([[1]], { k: NaN })).toThrow(RangeError);
        a.expect(() => rrf([[1]], { limit: -1 })).toThrow(RangeError);
        a.expect(() => rrf([[1]], { weights: [1, 2] })).toThrow(RangeError);
        a.expect(() => rrf([[1]], { bogus: 1 })).toThrow(TypeError);
        a.expect(() => rrf("not-array")).toThrow(TypeError);

        const det32 = new Uint32Array(2); det32.buffer.transfer();
        const det64 = new BigUint64Array(2); det64.buffer.transfer();
        a.expect(() => rrf([det32])).toThrow(/detached/i);
        a.expect(() => rrf([det64])).toThrow(/detached/i);
        const sab = new SharedArrayBuffer(16);
        a.expect(() => rrf([new Uint32Array(sab)])).toThrow(/SharedArrayBuffer/i);
        a.expect(() => rrf([new BigUint64Array(sab)])).toThrow(/SharedArrayBuffer/i);

        Object.defineProperty(Object.prototype, "ids", { configurable: true, set() { throw new Error("proto-set"); } });
        try { a.expect(rrf([[1, 2]]).ids.length).toBe(2); }
        finally { delete Object.prototype.ids; }
    });
});

m.run();

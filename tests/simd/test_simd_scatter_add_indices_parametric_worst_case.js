// covers: dyna:simd.scatterAdd
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as S from "dyna:simd";

const t = suite("simd-scatter-add-indices-worst-case");
const same = (x, y) => x.length === y.length && x.every((v, i) => Object.is(v, y[i]));
const KINDS = [["", Float32Array], ["f64", Float64Array]];
const pick = (name, prefix) => S[prefix ? prefix + name[0].toUpperCase() + name.slice(1) : name];

t.test("random indices match a scalar loop, repeats included", (a) => {
    const rng = makeRng(4473);
    for (const [prefix, A] of KINDS) {
        for (let k = 0; k < sanScale(2000, 200); k++) {
            const n = 1 + rng.int(70), m = 1 + rng.int(70);
            const src = A.from({ length: n }, () => rng.int(200) - 100), idx = Int32Array.from({ length: m }, () => rng.int(n));
            const dst = A.from({ length: n }, () => rng.int(50)), vals = A.from({ length: m }, () => rng.int(100) - 50), want = dst.slice();
            idx.forEach((j, i) => (want[j] += vals[i]));
            pick("scatterAdd", prefix)(dst, idx, vals);
            if (!(same(dst, want))) a.ok(false, prefix + " n=" + n + " m=" + m);
        }
        a.ok(true, prefix);
    }
});

t.test("one bad index anywhere leaves the output untouched", (a) => {
    for (const [prefix, A] of KINDS) {
        for (const at of [0, 1, 15, 16, 31]) {
            for (const bad of [-1, 8, 2147483647, -2147483648]) {
                const src = new A(8).fill(1), idx = new Int32Array(32);
                idx[at] = bad;
                const dst = new A(8).fill(7);
                a.throws(() => pick("scatterAdd", prefix)(dst, idx, new A(32).fill(1)), RangeError, prefix + " index " + bad + " at " + at);
                a.ok(dst.every((v) => v === 7), "wrote");
            }
        }
    }
});

t.test("an output that shares memory with an input is refused", (a) => {
    for (const [prefix, A] of KINDS) {
        const buf = new ArrayBuffer(256), x = new A(buf, 0, 8), overlap = new A(buf, 4 * A.BYTES_PER_ELEMENT, 8), idx = Int32Array.from({ length: 8 }, (_, i) => i);
        a.throws(() => pick("scatterAdd", prefix)(x, idx, overlap), undefined, prefix + " overlap");
    }
});

await t.run();

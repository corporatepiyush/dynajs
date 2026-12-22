// covers: dyna:simd.spmv
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as S from "dyna:simd";

const t = suite("simd-spmv-csr-worst-case");
const same = (x, y) => x.length === y.length && x.every((v, i) => Object.is(v, y[i]));
const KINDS = [["", Float32Array], ["f64", Float64Array]];
const pick = (name, prefix) => S[prefix ? prefix + name[0].toUpperCase() + name.slice(1) : name];

t.test("spmv matches a row loop and refuses a malformed CSR before writing", (a) => {
    const rng = makeRng(911);
    for (const [prefix, A] of KINDS) {
        for (let k = 0; k < sanScale(1500, 150); k++) {
            const rows = 1 + rng.int(12), cols = 1 + rng.int(12), ptr = [0], col = [], val = [];
            for (let r = 0; r < rows; r++) {
                for (let e = rng.int(5); e > 0; e--) (col.push(rng.int(cols)), val.push(rng.int(19) - 9));
                ptr.push(col.length);
            }
            const x = A.from({ length: cols }, () => rng.int(19) - 9), y = new A(rows).fill(99);
            const P = Int32Array.from(ptr), C = Int32Array.from(col), V = A.from(val);
            pick("spmv", prefix)(y, V, C, P, x);
            const want = A.from({ length: rows }, (_, r) => val.slice(ptr[r], ptr[r + 1]).reduce((s, v, i) => s + v * x[col[ptr[r] + i]], 0));
            if (!same(y, want)) a.ok(false, prefix + " spmv " + k);
        }
        const x = new A(2).fill(1), v = new A(2).fill(1), c = Int32Array.of(0, 1);
        for (const [what, cols, ptr] of [["first not 0", c, [1, 1, 2]], ["decreasing", c, [0, 2, 1]], ["short end", c, [0, 1, 1]], ["past end", c, [0, 1, 3]],
            ["negative", c, [0, -1, 2]], ["column past x", Int32Array.of(0, 2), [0, 1, 2]], ["negative column", Int32Array.of(-1, 0), [0, 1, 2]], ["rows + 1", c, [0, 2]]]) {
            const y = new A(2).fill(7);
            a.throws(() => pick("spmv", prefix)(y, v, cols, Int32Array.from(ptr), x), undefined, prefix + " " + what);
            a.ok(y[0] === 7 && y[1] === 7, prefix + " " + what + " wrote");
        }
    }
});

await t.run();

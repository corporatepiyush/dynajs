// covers: dyna:simd.spmv
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);
const IDX = (n, m) => Int32Array.from({ length: n }, (_, i) => (i * 5) % m);

await hostile(suite("simd-spmv-args-worst-case"), M.spmv, () => [F(3), F(6), IDX(6, 5), Int32Array.of(0, 2, 4, 6), F(5)]);

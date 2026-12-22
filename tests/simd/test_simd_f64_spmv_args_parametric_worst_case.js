// covers: dyna:simd.f64Spmv
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const D = (n) => Float64Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);
const IDX = (n, m) => Int32Array.from({ length: n }, (_, i) => (i * 5) % m);

await hostile(suite("simd-f64-spmv-args-worst-case"), M.f64Spmv, () => [D(3), D(6), IDX(6, 5), Int32Array.of(0, 2, 4, 6), D(5)]);

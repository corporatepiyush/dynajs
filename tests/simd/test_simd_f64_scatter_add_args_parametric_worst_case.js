// covers: dyna:simd.f64ScatterAdd
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const D = (n) => Float64Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);
const IDX = (n, m) => Int32Array.from({ length: n }, (_, i) => (i * 5) % m);

await hostile(suite("simd-f64-scatter-add-args-worst-case"), M.f64ScatterAdd, () => [D(8), IDX(12, 8), D(12)]);

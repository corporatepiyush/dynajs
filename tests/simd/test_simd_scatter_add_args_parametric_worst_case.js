// covers: dyna:simd.scatterAdd
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);
const IDX = (n, m) => Int32Array.from({ length: n }, (_, i) => (i * 5) % m);

await hostile(suite("simd-scatter-add-args-worst-case"), M.scatterAdd, () => [F(8), IDX(12, 8), F(12)]);

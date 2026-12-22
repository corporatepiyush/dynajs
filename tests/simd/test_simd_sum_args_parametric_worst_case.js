// covers: dyna:simd.sum
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-sum-args-worst-case"), M.sum, () => [F(19), 2, 9]);

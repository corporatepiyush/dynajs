// covers: dyna:simd.sparseDot
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-sparse-dot-args-worst-case"), M.sparseDot, () => [Int32Array.of(1, 4, 9), F(3), Int32Array.of(4, 9, 12), F(3)]);

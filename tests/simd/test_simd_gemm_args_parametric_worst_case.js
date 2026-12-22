// covers: dyna:simd.gemm
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-gemm-args-worst-case"), M.gemm, () => [F(20), F(30), F(24), 5, 4, 6, 1, 0]);

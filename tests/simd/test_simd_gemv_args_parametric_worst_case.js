// covers: dyna:simd.gemv
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-gemv-args-worst-case"), M.gemv, () => [F(5), F(35), F(7), 5, 7, 0.5]);

// covers: dyna:simd.gemvT
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-gemv-t-args-worst-case"), M.gemvT, () => [F(7), F(35), F(5), 5, 7, 0.5]);

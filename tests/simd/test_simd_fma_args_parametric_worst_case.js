// covers: dyna:simd.fma
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-fma-args-worst-case"), M.fma, () => [F(19), F(19), F(19)]);

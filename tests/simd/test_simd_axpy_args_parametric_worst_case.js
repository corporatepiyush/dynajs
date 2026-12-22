// covers: dyna:simd.axpy
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-axpy-args-worst-case"), M.axpy, () => [F(19), 0.5, F(19)]);

// covers: dyna:simd.f64Axpy
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const D = (n) => Float64Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-f64-axpy-args-worst-case"), M.f64Axpy, () => [D(19), 0.5, D(19)]);

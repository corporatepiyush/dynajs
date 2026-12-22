// covers: dyna:simd.f64Scale
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const D = (n) => Float64Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-f64-scale-args-worst-case"), M.f64Scale, () => [D(19), 2]);

// covers: dyna:simd.f64Dot
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const D = (n) => Float64Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-f64-dot-args-worst-case"), M.f64Dot, () => [D(19), D(19)]);

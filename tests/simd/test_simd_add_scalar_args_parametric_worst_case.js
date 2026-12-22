// covers: dyna:simd.addScalar
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-add-scalar-args-worst-case"), M.addScalar, () => [F(19), 2]);

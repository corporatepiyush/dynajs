// covers: dyna:simd.normL2
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-norm-l2-args-worst-case"), M.normL2, () => [F(19)]);

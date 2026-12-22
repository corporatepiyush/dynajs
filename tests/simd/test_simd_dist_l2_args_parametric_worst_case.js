// covers: dyna:simd.distL2
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-dist-l2-args-worst-case"), M.distL2, () => [F(19), F(19)]);

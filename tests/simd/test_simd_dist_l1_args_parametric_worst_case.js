// covers: dyna:simd.distL1
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-dist-l1-args-worst-case"), M.distL1, () => [F(19), F(19)]);

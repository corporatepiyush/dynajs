// covers: dyna:simd.tokenMerge
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-token-merge-args-worst-case"), M.tokenMerge, () => [new Float32Array(20), F(24), 6, 4, 1, null, null]);

// covers: dyna:simd.distCheb
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-dist-cheb-args-worst-case"), M.distCheb, () => [F(19), F(19)]);

// covers: dyna:simd.fsqQuantize
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-fsq-quantize-args-worst-case"), M.fsqQuantize, () => [F(12), Int32Array.of(8, 5, 3), new Int32Array(4), new Float32Array(12)]);

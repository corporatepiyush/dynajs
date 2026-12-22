// covers: dyna:simd.lutGemm
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);
const B = (n) => Uint8Array.from({ length: n }, (_, i) => (i * 53) % 256);

await hostile(suite("simd-lut-gemm-args-worst-case"), M.lutGemm, () => [new Float32Array(6), B(4), F(8), 2, 1, 8, 2, null]);

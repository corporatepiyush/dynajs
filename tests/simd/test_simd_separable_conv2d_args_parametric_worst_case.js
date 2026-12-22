// covers: dyna:simd.separableConv2d
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);
const B = (n) => Uint8Array.from({ length: n }, (_, i) => (i * 53) % 256);

await hostile(suite("simd-separable-conv2d-args-worst-case"), M.separableConv2d, () => [new Float32Array(24), B(24), 6, 4, F(3), F(5)]);

// covers: dyna:simd.conv2d3x3
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);
const B = (n) => Uint8Array.from({ length: n }, (_, i) => (i * 53) % 256);

await hostile(suite("simd-conv2d3x3-args-worst-case"), M.conv2d3x3, () => [new Float32Array(24), B(24), 6, 4, F(9)]);

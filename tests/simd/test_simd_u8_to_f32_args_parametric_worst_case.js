// covers: dyna:simd.u8ToF32
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const B = (n) => Uint8Array.from({ length: n }, (_, i) => (i * 53) % 256);

await hostile(suite("simd-u8-to-f32-args-worst-case"), M.u8ToF32, () => [new Float32Array(19), B(19), 0.5, 1]);

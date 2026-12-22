// covers: dyna:simd.f32ToU8
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 2);

await hostile(suite("simd-f32-to-u8-args-worst-case"), M.f32ToU8, () => [new Uint8Array(19), F(19), 2, 1]);

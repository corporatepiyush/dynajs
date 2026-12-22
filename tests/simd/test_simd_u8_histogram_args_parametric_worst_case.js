// covers: dyna:simd.u8Histogram
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const B = (n) => Uint8Array.from({ length: n }, (_, i) => (i * 53) % 256);

await hostile(suite("simd-u8-histogram-args-worst-case"), M.u8Histogram, () => [new Uint32Array(256), B(40), 4, 16]);

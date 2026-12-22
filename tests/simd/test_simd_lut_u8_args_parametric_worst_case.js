// covers: dyna:simd.lutU8
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const B = (n) => Uint8Array.from({ length: n }, (_, i) => (i * 53) % 256);

await hostile(suite("simd-lut-u8-args-worst-case"), M.lutU8, () => [new Uint8Array(19), B(19), B(256)]);

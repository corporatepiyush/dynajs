// covers: dyna:simd.hammingPopcnt
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const B = (n) => Uint8Array.from({ length: n }, (_, i) => (i * 53) % 256);

await hostile(suite("simd-hamming-popcnt-args-worst-case"), M.hammingPopcnt, () => [B(40), B(40), 4, 16]);

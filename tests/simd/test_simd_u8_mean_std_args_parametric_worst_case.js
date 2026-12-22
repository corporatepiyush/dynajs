// covers: dyna:simd.u8MeanStd
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const B = (n) => Uint8Array.from({ length: n }, (_, i) => (i * 53) % 256);

await hostile(suite("simd-u8-mean-std-args-worst-case"), M.u8MeanStd, () => [B(19)]);

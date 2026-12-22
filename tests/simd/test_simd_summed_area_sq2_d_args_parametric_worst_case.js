// covers: dyna:simd.summedAreaSq2D
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const B = (n) => Uint8Array.from({ length: n }, (_, i) => (i * 53) % 256);

await hostile(suite("simd-summed-area-sq2-d-args-worst-case"), M.summedAreaSq2D, () => [new Float64Array(7 * 5), B(24), 6, 4]);

// covers: dyna:simd.fastScanAdc4
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const B = (n) => Uint8Array.from({ length: n }, (_, i) => (i * 53) % 256);

await hostile(suite("simd-fast-scan-adc4-args-worst-case"), M.fastScanAdc4, () => [new Uint16Array(32), B(32), B(32), 2, 32]);

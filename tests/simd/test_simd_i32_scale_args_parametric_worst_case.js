// covers: dyna:simd.i32Scale
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const I = (n) => Int32Array.from({ length: n }, (_, i) => (i % 9) - 4);

await hostile(suite("simd-i32-scale-args-worst-case"), M.i32Scale, () => [I(19), 3]);

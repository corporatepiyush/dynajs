// covers: dyna:simd.i32Dot
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const I = (n) => Int32Array.from({ length: n }, (_, i) => (i % 9) - 4);

await hostile(suite("simd-i32-dot-args-worst-case"), M.i32Dot, () => [I(19), I(19)]);

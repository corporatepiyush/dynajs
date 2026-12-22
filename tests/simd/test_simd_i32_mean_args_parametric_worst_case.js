// covers: dyna:simd.i32Mean
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:simd";

const I = (n) => Int32Array.from({ length: n }, (_, i) => (i % 9) - 4);

await hostile(suite("simd-i32-mean-args-worst-case"), M.i32Mean, () => [I(19)]);

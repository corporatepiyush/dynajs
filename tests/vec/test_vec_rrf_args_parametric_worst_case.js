// covers: dyna:vec.rrf
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:vec";

await hostile(suite("vec-rrf-args-worst-case"), M.rrf, () => [[[1, 2, 3], new Uint32Array([3, 4])]]);

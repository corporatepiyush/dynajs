// covers: dyna:vec.maxSimBatch
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:vec";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("vec-max-sim-batch-args-worst-case"), M.maxSimBatch, () => [F(12), F(20), Uint32Array.of(2, 3), 3, 4]);

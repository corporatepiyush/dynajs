// covers: dyna:vec.maxSim
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:vec";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("vec-max-sim-args-worst-case"), M.maxSim, () => [F(12), F(20), 3, 5, 4]);

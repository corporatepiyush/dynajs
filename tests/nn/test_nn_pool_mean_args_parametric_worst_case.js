// covers: dyna:nn.poolMean
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("nn-pool-mean-args-worst-case"), M.poolMean, () => [F(4), F(12), 3, 4, new Uint8Array(3).fill(1), 4]);

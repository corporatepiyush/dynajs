// covers: dyna:nn.l2norm
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("nn-l2norm-args-worst-case"), M.l2norm, () => [F(12), 3, 4, 1e-6]);

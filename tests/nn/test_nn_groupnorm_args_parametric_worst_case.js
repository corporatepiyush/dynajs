// covers: dyna:nn.groupnorm
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("nn-groupnorm-args-worst-case"), M.groupnorm, () => [F(16), F(16), F(4), F(4), 2, 4, 2, 2, 1e-5]);

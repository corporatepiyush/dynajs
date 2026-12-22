// covers: dyna:nn.rmsnorm
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("nn-rmsnorm-args-worst-case"), M.rmsnorm, () => [F(12), F(12), F(4), 3, 4, 1e-5]);

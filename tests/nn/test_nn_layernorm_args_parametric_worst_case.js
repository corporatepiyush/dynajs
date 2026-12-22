// covers: dyna:nn.layernorm
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("nn-layernorm-args-worst-case"), M.layernorm, () => [F(12), F(12), F(4), F(4), 3, 4, {}]);

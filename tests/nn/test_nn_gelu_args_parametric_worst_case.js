// covers: dyna:nn.gelu
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("nn-gelu-args-worst-case"), M.gelu, () => [F(12), F(12), {}]);

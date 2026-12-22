// covers: dyna:nn.attention
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("nn-attention-args-worst-case"), M.attention, () => [F(8), F(8), F(12), F(12), 2, 3, 4]);

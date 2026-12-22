// covers: dyna:nn.rope
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("nn-rope-args-worst-case"), M.rope, () => [F(16), F(16), 2, 2, 4]);

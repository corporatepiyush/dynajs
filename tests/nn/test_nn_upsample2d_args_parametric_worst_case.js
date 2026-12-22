// covers: dyna:nn.upsample2d
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("nn-upsample2d-args-worst-case"), M.upsample2d, () => [F(16), F(4), 1, 1, 2, 2, 4, 4]);

// covers: dyna:nn.gruStep
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("nn-gru-step-args-worst-case"), M.gruStep, () => [F(3), F(4), F(3), F(36), F(27), F(9), F(9), 4, 3]);

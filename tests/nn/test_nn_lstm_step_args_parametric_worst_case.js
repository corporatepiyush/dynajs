// covers: dyna:nn.lstmStep
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("nn-lstm-step-args-worst-case"), M.lstmStep, () => [F(3), F(3), F(4), F(3), F(3), F(48), F(36), F(12), F(12), 4, 3]);

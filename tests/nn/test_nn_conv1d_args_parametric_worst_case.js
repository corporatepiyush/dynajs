// covers: dyna:nn.conv1d
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);
const CONV1 = { cIn: 2, lenIn: 8, cOut: 3, k: 3, stride: 1, pad: 1 };

await hostile(suite("nn-conv1d-args-worst-case"), M.conv1d, () => [F(24), F(16), F(18), F(3), CONV1]);

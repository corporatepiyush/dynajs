// covers: dyna:nn.conv2d
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);
const CONV2 = { cIn: 2, hIn: 5, wIn: 4, cOut: 3, kh: 3, kw: 3, ph: 1, pw: 1 };

await hostile(suite("nn-conv2d-args-worst-case"), M.conv2d, () => [F(60), F(40), F(54), F(3), CONV2]);

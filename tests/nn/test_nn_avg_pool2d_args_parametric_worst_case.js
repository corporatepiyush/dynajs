// covers: dyna:nn.avgPool2d
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);
const POOL = { c: 2, hIn: 4, wIn: 4, kh: 2, kw: 2, sh: 2, sw: 2 };

await hostile(suite("nn-avg-pool2d-args-worst-case"), M.avgPool2d, () => [F(8), F(32), POOL]);

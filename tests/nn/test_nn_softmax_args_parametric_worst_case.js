// covers: dyna:nn.softmax
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("nn-softmax-args-worst-case"), M.softmax, () => [F(12), F(12), 3, 4, new Uint8Array(4).fill(1)]);

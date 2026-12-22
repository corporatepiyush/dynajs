// covers: dyna:nn.ctcGreedyDecode
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("nn-ctc-greedy-decode-args-worst-case"), M.ctcGreedyDecode, () => [F(15), 3, 5, { blank: 0 }]);

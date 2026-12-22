// covers: dyna:nn.pixelShuffle
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("nn-pixel-shuffle-args-worst-case"), M.pixelShuffle, () => [F(16), F(16), 1, 1, 2, 2, 2]);

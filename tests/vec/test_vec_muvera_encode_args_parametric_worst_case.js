// covers: dyna:vec.muveraEncode
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:vec";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);

await hostile(suite("vec-muvera-encode-args-worst-case"), M.muveraEncode, () => [F(12), 3, 4, {}]);

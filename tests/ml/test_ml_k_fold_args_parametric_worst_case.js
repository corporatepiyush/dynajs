// covers: dyna:ml.kFold
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ml";

await hostile(suite("ml-k-fold-args-worst-case"), M.kFold, () => [20, { k: 4, seed: 1 }]);

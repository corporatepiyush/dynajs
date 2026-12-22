// covers: dyna:ml.stratifiedKFold
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ml";

const y = () => Float64Array.from({ length: 8 }, (_, i) => i % 2);

await hostile(suite("ml-stratified-k-fold-args-worst-case"), M.stratifiedKFold, () => [y(), { k: 2, seed: 1 }]);

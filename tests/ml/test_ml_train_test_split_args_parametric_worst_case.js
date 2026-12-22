// covers: dyna:ml.trainTestSplit
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ml";

await hostile(suite("ml-train-test-split-args-worst-case"), M.trainTestSplit, () => [20, { testSize: 0.25, seed: 1 }]);

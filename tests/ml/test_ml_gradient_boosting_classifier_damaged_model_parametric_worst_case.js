// covers: dyna:ml.GradientBoostingClassifier
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-gradient-boosting-classifier-damaged-model-worst-case"), M.GradientBoostingClassifier, [{ nEstimators: 3 }]);

// covers: dyna:ml.XGBClassifier
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-xgb-classifier-damaged-model-worst-case"), M.XGBClassifier, [{ nEstimators: 3 }]);

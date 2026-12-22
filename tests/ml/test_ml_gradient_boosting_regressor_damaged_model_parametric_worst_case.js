// covers: dyna:ml.GradientBoostingRegressor
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-gradient-boosting-regressor-damaged-model-worst-case"), M.GradientBoostingRegressor, [{ nEstimators: 3 }]);

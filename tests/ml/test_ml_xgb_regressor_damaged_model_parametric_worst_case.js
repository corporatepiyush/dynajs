// covers: dyna:ml.XGBRegressor
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-xgb-regressor-damaged-model-worst-case"), M.XGBRegressor, [{ nEstimators: 3 }]);

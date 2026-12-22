// covers: dyna:ml.RandomForestRegressor
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-random-forest-regressor-damaged-model-worst-case"), M.RandomForestRegressor, [{ nEstimators: 3 }]);

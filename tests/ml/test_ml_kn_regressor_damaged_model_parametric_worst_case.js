// covers: dyna:ml.KNRegressor
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-kn-regressor-damaged-model-worst-case"), M.KNRegressor, [3]);

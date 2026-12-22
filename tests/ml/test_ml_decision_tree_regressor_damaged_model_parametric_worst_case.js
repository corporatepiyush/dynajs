// covers: dyna:ml.DecisionTreeRegressor
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-decision-tree-regressor-damaged-model-worst-case"), M.DecisionTreeRegressor, []);

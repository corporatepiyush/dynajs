// covers: dyna:ml.RandomForestClassifier
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-random-forest-classifier-damaged-model-worst-case"), M.RandomForestClassifier, [{ nEstimators: 3 }]);

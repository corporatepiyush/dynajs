// covers: dyna:ml.LogisticRegression
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-logistic-regression-damaged-model-worst-case"), M.LogisticRegression, []);

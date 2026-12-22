// covers: dyna:ml.DecisionTreeClassifier
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-decision-tree-classifier-damaged-model-worst-case"), M.DecisionTreeClassifier, []);

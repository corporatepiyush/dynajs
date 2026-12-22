// covers: dyna:ml.KNClassifier
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-kn-classifier-damaged-model-worst-case"), M.KNClassifier, [3]);

// covers: dyna:ml.GaussianNB
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-gaussian-nb-damaged-model-worst-case"), M.GaussianNB, []);

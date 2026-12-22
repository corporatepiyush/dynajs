// covers: dyna:ml.GaussianMixture
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-gaussian-mixture-damaged-model-worst-case"), M.GaussianMixture, [2], { target: false });

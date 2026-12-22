// covers: dyna:ml.PCA
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-pca-damaged-model-worst-case"), M.PCA, [2], { target: false, use: "transform" });

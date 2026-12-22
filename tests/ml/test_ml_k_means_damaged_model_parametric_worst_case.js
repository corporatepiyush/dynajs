// covers: dyna:ml.KMeans
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-k-means-damaged-model-worst-case"), M.KMeans, [2], { target: false });

// covers: dyna:ml.StandardScaler
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-standard-scaler-damaged-model-worst-case"), M.StandardScaler, [], { target: false, use: "transform" });

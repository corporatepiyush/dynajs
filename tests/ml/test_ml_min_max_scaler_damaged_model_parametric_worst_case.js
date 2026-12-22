// covers: dyna:ml.MinMaxScaler
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-min-max-scaler-damaged-model-worst-case"), M.MinMaxScaler, [], { target: false, use: "transform" });

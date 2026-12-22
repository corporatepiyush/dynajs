// covers: dyna:ml.SVC
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-svc-damaged-model-worst-case"), M.SVC, []);

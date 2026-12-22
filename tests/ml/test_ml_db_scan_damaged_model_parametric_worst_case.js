// covers: dyna:ml.DBScan
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-db-scan-damaged-model-worst-case"), M.DBScan, [], { target: false, use: "" });

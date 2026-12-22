// covers: dyna:ml.LinearRegression
import { suite } from "../lib/kit.js";
import { modelDamage } from "./model_cases.js";
import * as M from "dyna:ml";

await modelDamage(suite("ml-linear-regression-damaged-model-worst-case"), M.LinearRegression, []);

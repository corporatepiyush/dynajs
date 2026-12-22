// covers: dyna:validate.isIP
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-ip-cases-parametric"), "isIP", V.isIP);

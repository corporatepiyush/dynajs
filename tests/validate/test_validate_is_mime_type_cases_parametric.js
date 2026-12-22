// covers: dyna:validate.isMimeType
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-mime-type-cases-parametric"), "isMimeType", V.isMimeType);

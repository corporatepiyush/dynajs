// covers: dyna:validate.isRFC3339
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-rfc3339-cases-parametric"), "isRFC3339", V.isRFC3339);

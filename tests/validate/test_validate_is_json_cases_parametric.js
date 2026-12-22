// covers: dyna:validate.isJSON
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-json-cases-parametric"), "isJSON", V.isJSON);

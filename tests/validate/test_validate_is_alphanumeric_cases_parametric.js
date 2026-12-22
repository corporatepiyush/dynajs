// covers: dyna:validate.isAlphanumeric
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-alphanumeric-cases-parametric"), "isAlphanumeric", V.isAlphanumeric);

// covers: dyna:validate.isNumeric
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-numeric-cases-parametric"), "isNumeric", V.isNumeric);

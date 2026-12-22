// covers: dyna:validate.isDateString
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-date-string-cases-parametric"), "isDateString", V.isDateString);

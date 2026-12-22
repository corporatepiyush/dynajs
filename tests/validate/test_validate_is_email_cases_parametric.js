// covers: dyna:validate.isEmail
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-email-cases-parametric"), "isEmail", V.isEmail);

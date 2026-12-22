// covers: dyna:validate.isIBAN
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-iban-cases-parametric"), "isIBAN", V.isIBAN);

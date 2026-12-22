// covers: dyna:validate.isE164
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-e164-cases-parametric"), "isE164", V.isE164);

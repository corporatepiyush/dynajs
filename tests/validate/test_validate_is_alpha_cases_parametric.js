// covers: dyna:validate.isAlpha
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-alpha-cases-parametric"), "isAlpha", V.isAlpha);

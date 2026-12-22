// covers: dyna:validate.isIPv4
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-i-pv4-cases-parametric"), "isIPv4", V.isIPv4);

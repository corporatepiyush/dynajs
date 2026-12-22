// covers: dyna:validate.isIPv6
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-i-pv6-cases-parametric"), "isIPv6", V.isIPv6);

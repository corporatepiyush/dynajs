// covers: dyna:validate.isDomain
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-domain-cases-parametric"), "isDomain", V.isDomain);

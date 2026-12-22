// covers: dyna:validate.isPort
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-port-cases-parametric"), "isPort", V.isPort);

// covers: dyna:validate.isUUID
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-uuid-cases-parametric"), "isUUID", V.isUUID);

// covers: dyna:validate.isHex
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-hex-cases-parametric"), "isHex", V.isHex);

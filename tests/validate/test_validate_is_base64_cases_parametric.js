// covers: dyna:validate.isBase64
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-base64-cases-parametric"), "isBase64", V.isBase64);

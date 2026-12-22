// covers: dyna:validate.isBase64Url
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-base64-url-cases-parametric"), "isBase64Url", V.isBase64Url);

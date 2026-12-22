// covers: dyna:validate.isJSON
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-json-cases-worst-case"), V.isJSON, undefined);

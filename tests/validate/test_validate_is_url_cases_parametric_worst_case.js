// covers: dyna:validate.isURL
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-url-cases-worst-case"), V.isURL, undefined);

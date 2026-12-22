// covers: dyna:validate.isAlphanumeric
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-alphanumeric-cases-worst-case"), V.isAlphanumeric, "a1");

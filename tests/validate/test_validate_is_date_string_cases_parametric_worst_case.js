// covers: dyna:validate.isDateString
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-date-string-cases-worst-case"), V.isDateString, "2024-01-01");

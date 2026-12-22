// covers: dyna:validate.isMimeType
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-mime-type-cases-worst-case"), V.isMimeType, "a/b");

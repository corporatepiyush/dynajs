// covers: dyna:validate.isRFC3339
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-rfc3339-cases-worst-case"), V.isRFC3339, "2024-01-01T00:00:00Z");

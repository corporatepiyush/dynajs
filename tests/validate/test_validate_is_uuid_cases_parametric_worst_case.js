// covers: dyna:validate.isUUID
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-uuid-cases-worst-case"), V.isUUID, "123e4567-e89b-12d3-a456-426614174000");

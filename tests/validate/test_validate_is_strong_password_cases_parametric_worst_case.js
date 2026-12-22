// covers: dyna:validate.isStrongPassword
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-strong-password-cases-worst-case"), V.isStrongPassword, undefined);

// covers: dyna:validate.isEmail
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-email-cases-worst-case"), V.isEmail, "a@b.co");

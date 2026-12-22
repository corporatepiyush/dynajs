// covers: dyna:validate.isE164
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-e164-cases-worst-case"), V.isE164, "+14155550100");

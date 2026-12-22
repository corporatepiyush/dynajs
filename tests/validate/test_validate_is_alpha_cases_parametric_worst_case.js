// covers: dyna:validate.isAlpha
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-alpha-cases-worst-case"), V.isAlpha, "abc");

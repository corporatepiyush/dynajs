// covers: dyna:validate.isIPv4
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-i-pv4-cases-worst-case"), V.isIPv4, "1.2.3.4");

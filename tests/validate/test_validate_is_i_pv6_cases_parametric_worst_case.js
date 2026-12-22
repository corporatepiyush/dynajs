// covers: dyna:validate.isIPv6
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-i-pv6-cases-worst-case"), V.isIPv6, "::1");

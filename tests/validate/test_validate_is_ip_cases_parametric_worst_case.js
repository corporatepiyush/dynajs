// covers: dyna:validate.isIP
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-ip-cases-worst-case"), V.isIP, "::1");

// covers: dyna:validate.isDomain
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-domain-cases-worst-case"), V.isDomain, "example.com");

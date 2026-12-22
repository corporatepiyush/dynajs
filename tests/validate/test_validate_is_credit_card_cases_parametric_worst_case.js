// covers: dyna:validate.isCreditCard
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-credit-card-cases-worst-case"), V.isCreditCard, "4111111111111111");

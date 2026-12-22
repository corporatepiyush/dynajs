// covers: dyna:validate.isCreditCard
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-credit-card-cases-parametric"), "isCreditCard", V.isCreditCard);

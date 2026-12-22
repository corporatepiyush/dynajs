// covers: dyna:validate.isIBAN
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-iban-cases-worst-case"), V.isIBAN, "DE89370400440532013000");

// covers: dyna:validate.isBase64
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-base64-cases-worst-case"), V.isBase64, "YWJj");

// covers: dyna:validate.isJWT
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-jwt-cases-worst-case"), V.isJWT, undefined);

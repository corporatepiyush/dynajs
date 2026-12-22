// covers: dyna:validate.isHex
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-hex-cases-worst-case"), V.isHex, "ab");

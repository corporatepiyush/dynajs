// covers: dyna:validate.isAscii
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-ascii-cases-worst-case"), V.isAscii, undefined);

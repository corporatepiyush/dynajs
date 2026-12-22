// covers: dyna:validate.isHexColor
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-hex-color-cases-worst-case"), V.isHexColor, "#fff");

// covers: dyna:validate.isHexColor
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-hex-color-cases-parametric"), "isHexColor", V.isHexColor);

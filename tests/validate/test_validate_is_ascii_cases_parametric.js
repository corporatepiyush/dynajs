// covers: dyna:validate.isAscii
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-ascii-cases-parametric"), "isAscii", V.isAscii);

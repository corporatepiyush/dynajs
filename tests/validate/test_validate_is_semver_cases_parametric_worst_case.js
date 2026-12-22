// covers: dyna:validate.isSemver
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-semver-cases-worst-case"), V.isSemver, "1.2.3", false);

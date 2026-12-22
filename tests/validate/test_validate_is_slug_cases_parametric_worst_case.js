// covers: dyna:validate.isSlug
import { suite } from "../lib/kit.js";
import { hostile } from "./predicate_cases.js";
import * as V from "dyna:validate";

await hostile(suite("validate-is-slug-cases-worst-case"), V.isSlug, "a-b");

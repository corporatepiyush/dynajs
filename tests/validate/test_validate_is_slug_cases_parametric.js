// covers: dyna:validate.isSlug
import { suite } from "../lib/kit.js";
import { labelled } from "./predicate_cases.js";
import * as V from "dyna:validate";

await labelled(suite("validate-is-slug-cases-parametric"), "isSlug", V.isSlug);

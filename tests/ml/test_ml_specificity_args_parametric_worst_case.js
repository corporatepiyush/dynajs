// covers: dyna:ml.specificity
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ml";

const y = () => Float64Array.from({ length: 8 }, (_, i) => i % 2);

await hostile(suite("ml-specificity-args-worst-case"), M.specificity, () => [y(), y(), 1]);

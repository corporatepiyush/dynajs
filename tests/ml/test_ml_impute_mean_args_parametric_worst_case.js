// covers: dyna:ml.imputeMean
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ml";

const X = () => Float64Array.from({ length: 24 }, (_, i) => ((i * 7) % 11) / 3);

await hostile(suite("ml-impute-mean-args-worst-case"), M.imputeMean, () => [X(), 8, 3]);

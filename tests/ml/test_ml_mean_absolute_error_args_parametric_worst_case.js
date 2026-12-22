// covers: dyna:ml.meanAbsoluteError
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ml";

const Y = () => Float64Array.from({ length: 8 }, (_, i) => (i * 3) % 5);

await hostile(suite("ml-mean-absolute-error-args-worst-case"), M.meanAbsoluteError, () => [Y(), Y()]);

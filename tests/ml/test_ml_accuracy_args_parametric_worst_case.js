// covers: dyna:ml.accuracy
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ml";

const y = () => Float64Array.from({ length: 8 }, (_, i) => i % 2);

await hostile(suite("ml-accuracy-args-worst-case"), M.accuracy, () => [y(), y()]);

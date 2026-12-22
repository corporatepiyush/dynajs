// covers: dyna:ml.rocAuc
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ml";

const y = () => Float64Array.from({ length: 8 }, (_, i) => i % 2);
const Y = () => Float64Array.from({ length: 8 }, (_, i) => (i * 3) % 5);

await hostile(suite("ml-roc-auc-args-worst-case"), M.rocAuc, () => [y(), Y(), 1]);

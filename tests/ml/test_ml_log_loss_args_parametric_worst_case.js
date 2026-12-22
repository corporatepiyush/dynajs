// covers: dyna:ml.logLoss
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ml";

const y = () => Float64Array.from({ length: 8 }, (_, i) => i % 2);

await hostile(suite("ml-log-loss-args-worst-case"), M.logLoss, () => [y(), Float64Array.from(y(), (v) => 0.1 + 0.8 * v)]);

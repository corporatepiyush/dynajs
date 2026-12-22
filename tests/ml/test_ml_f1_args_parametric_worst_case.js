// covers: dyna:ml.f1
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ml";

const y = () => Float64Array.from({ length: 8 }, (_, i) => i % 2);

await hostile(suite("ml-f1-args-worst-case"), M.f1, () => [y(), y(), 1]);

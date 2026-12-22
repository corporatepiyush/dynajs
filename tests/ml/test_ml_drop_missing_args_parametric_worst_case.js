// covers: dyna:ml.dropMissing
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ml";

const X = () => Float64Array.from({ length: 24 }, (_, i) => ((i * 7) % 11) / 3);
const y = () => Float64Array.from({ length: 8 }, (_, i) => i % 2);

await hostile(suite("ml-drop-missing-args-worst-case"), M.dropMissing, () => [X(), y(), 8, 3]);

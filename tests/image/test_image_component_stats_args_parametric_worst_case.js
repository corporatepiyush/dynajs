// covers: dyna:image.componentStats
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-component-stats-args-worst-case"), M.componentStats, () => [new Uint32Array(10), new Uint32Array(48).map((_, i) => i % 3), 8, 6, 2]);

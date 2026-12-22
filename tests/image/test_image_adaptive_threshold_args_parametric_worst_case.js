// covers: dyna:image.adaptiveThreshold
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-adaptive-threshold-args-worst-case"), M.adaptiveThreshold, () => [new Uint8Array(48), new Uint8Array(48).map((_, i) => (i * 37) % 256), 8, 6, 2, 0.1, "mean"]);

// covers: dyna:image.otsuThreshold
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-otsu-threshold-args-worst-case"), M.otsuThreshold, () => [new Uint32Array(256).map((_, i) => i % 5)]);

// covers: dyna:image.nms
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-nms-args-worst-case"), M.nms, () => [new Uint32Array(2), new Float32Array([0, 0, 2, 2, 1, 1, 3, 3]), new Float32Array([0.9, 0.8]), 0.5]);

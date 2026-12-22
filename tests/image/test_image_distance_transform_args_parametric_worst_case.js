// covers: dyna:image.distanceTransform
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-distance-transform-args-worst-case"), M.distanceTransform, () => [new Float32Array(48), new Uint8Array(48).map((_, i) => (i * 37) % 256), 8, 6]);

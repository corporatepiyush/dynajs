// covers: dyna:image.warpPerspective
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-warp-perspective-args-worst-case"), M.warpPerspective, () => [new Uint8Array(48), new Uint8Array(48).map((_, i) => (i * 37) % 256), 8, 6, 8, 6, new Float64Array([1, 0, 0, 0, 1, 0, 0, 0, 1])]);

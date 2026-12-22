// covers: dyna:image.rgbToHsv
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-rgb-to-hsv-args-worst-case"), M.rgbToHsv, () => [new Float32Array(48), new Uint8Array(48).map((_, i) => (i * 37) % 256)]);

// covers: dyna:image.hsvToRgb
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-hsv-to-rgb-args-worst-case"), M.hsvToRgb, () => [new Uint8Array(48), new Float32Array(48).map((_, i) => (i % 11) / 11)]);

// covers: dyna:image.rgbToYCbCr
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-rgb-to-y-cb-cr-args-worst-case"), M.rgbToYCbCr, () => [new Uint8Array(48), new Uint8Array(48).map((_, i) => (i * 37) % 256)]);

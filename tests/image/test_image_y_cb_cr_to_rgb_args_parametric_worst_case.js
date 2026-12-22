// covers: dyna:image.yCbCrToRgb
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-y-cb-cr-to-rgb-args-worst-case"), M.yCbCrToRgb, () => [new Uint8Array(48), new Uint8Array(48).map((_, i) => (i * 37) % 256)]);

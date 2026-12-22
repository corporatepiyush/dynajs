// covers: dyna:image.ssim
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-ssim-args-worst-case"), M.ssim, () => [new Uint8Array(48).map((_, i) => (i * 37) % 256), new Uint8Array(48).map((_, i) => (i * 37) % 256), 8, 6, 3]);

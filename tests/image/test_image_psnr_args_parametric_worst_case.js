// covers: dyna:image.psnr
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-psnr-args-worst-case"), M.psnr, () => [new Uint8Array(48).map((_, i) => (i * 37) % 256), new Uint8Array(48).map((_, i) => (i * 37) % 256), 255]);

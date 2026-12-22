// covers: dyna:image.shiTomasiResponse
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-shi-tomasi-response-args-worst-case"), M.shiTomasiResponse, () => [new Float32Array(48), new Uint8Array(48).map((_, i) => (i * 37) % 256), 8, 6, 2]);

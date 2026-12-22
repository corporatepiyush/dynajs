// covers: dyna:image.harrisResponse
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-harris-response-args-worst-case"), M.harrisResponse, () => [new Float32Array(48), new Uint8Array(48).map((_, i) => (i * 37) % 256), 8, 6, 0.04, 2]);

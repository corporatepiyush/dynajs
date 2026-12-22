// covers: dyna:image.pyrDown
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-pyr-down-args-worst-case"), M.pyrDown, () => [new Uint8Array(12), new Uint8Array(48).map((_, i) => (i * 37) % 256), 8, 6]);

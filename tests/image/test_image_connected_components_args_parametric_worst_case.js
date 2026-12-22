// covers: dyna:image.connectedComponents
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-connected-components-args-worst-case"), M.connectedComponents, () => [new Uint32Array(48), new Uint8Array(48).map((_, i) => (i * 37) % 256), 8, 6, 8]);

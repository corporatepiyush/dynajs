// covers: dyna:image.remap
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-remap-args-worst-case"), M.remap, () => [new Uint8Array(48), new Uint8Array(48).map((_, i) => (i * 37) % 256), 8, 6, 8, 6, new Float32Array(48).map((_, i) => (i % 11) / 11), new Float32Array(48).map((_, i) => (i % 11) / 11)]);

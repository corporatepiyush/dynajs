// covers: dyna:image.bilateralFilter
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-bilateral-filter-args-worst-case"), M.bilateralFilter, () => [new Uint8Array(48), new Uint8Array(48).map((_, i) => (i * 37) % 256), 8, 6, 2, 1.5, 20]);

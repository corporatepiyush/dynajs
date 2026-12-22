// covers: dyna:image.equalizeHistLut
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-equalize-hist-lut-args-worst-case"), M.equalizeHistLut, () => [new Uint8Array(256), new Uint32Array(256).fill(3)]);

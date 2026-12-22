// covers: dyna:image.templateMatchNcc
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-template-match-ncc-args-worst-case"), M.templateMatchNcc, () => [new Float32Array(30), new Uint8Array(48).map((_, i) => (i * 37) % 256), 8, 6, new Uint8Array(6).map((_, i) => i * 40), 3, 2]);

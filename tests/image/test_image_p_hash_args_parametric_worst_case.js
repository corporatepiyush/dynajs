// covers: dyna:image.pHash
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-p-hash-args-worst-case"), M.pHash, () => [{ data: new Uint8Array(48).map((_, i) => (i * 37) % 256), width: 8, height: 6, channels: 1 }]);

// covers: dyna:image.dHash
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-d-hash-args-worst-case"), M.dHash, () => [{ data: new Uint8Array(48).map((_, i) => (i * 37) % 256), width: 8, height: 6, channels: 1 }]);

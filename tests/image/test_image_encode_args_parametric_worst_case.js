// covers: dyna:image.encode
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-encode-args-worst-case"), M.encode, () => [{ data: new Uint8Array(48).map((_, i) => (i * 37) % 256), width: 4, height: 4, channels: 3 }, "png"]);

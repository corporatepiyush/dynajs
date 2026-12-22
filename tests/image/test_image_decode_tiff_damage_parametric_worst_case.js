// covers: dyna:image.decode
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:image";

const PIXELS = () => ({ data: new Uint8Array(20 * 14 * 3).map((_, i) => (i * 31) % 251), width: 20, height: 14, channels: 3 });

await damaged(suite("image-decode-tiff-damage-worst-case"), (u) => M.decode(u), await M.encode(PIXELS(), "tiff"), { name: "decode" });

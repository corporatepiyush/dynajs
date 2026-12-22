// covers: dyna:image.open
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:image";

const PIXELS = () => ({ data: new Uint8Array(20 * 14 * 3).map((_, i) => (i * 31) % 251), width: 20, height: 14, channels: 3 });

await damaged(suite("image-open-png-damage-worst-case"), async (u) => { const im = M.open(u); try { await im.resize(8).toBuffer(); } finally { im.close(); } }, await M.encode(PIXELS(), "png"), { name: "open" });

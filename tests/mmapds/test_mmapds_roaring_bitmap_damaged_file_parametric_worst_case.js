// covers: dyna:mmapds.RoaringBitmap
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-roaring-bitmap-damaged-file-worst-case"), M.RoaringBitmap, (p) => new M.RoaringBitmap({ path: p }), async (x) => { for (let i = 0; i < 5000; i += 3) x.add(i * 11); });

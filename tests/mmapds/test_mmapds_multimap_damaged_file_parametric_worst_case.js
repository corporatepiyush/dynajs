// covers: dyna:mmapds.Multimap
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-multimap-damaged-file-worst-case"), M.Multimap, (p) => new M.Multimap({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.put("k" + (i % 9), i); });

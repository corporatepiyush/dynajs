// covers: dyna:mmapds.BiMap
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-bi-map-damaged-file-worst-case"), M.BiMap, (p) => new M.BiMap({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.set("k" + i, "v" + i); });

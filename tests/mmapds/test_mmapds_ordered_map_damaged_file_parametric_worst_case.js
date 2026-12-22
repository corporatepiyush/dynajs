// covers: dyna:mmapds.OrderedMap
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-ordered-map-damaged-file-worst-case"), M.OrderedMap, (p) => new M.OrderedMap({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.set("k" + i, i); });

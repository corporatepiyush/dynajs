// covers: dyna:mmapds.RangeMap
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-range-map-damaged-file-worst-case"), M.RangeMap, (p) => new M.RangeMap({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.put(i * 4, i * 4 + 2, i); });

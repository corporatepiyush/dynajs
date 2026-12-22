// covers: dyna:mmapds.SortedMap
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-sorted-map-damaged-file-worst-case"), M.SortedMap, (p) => new M.SortedMap({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.set((i * 17) % 41, i); });

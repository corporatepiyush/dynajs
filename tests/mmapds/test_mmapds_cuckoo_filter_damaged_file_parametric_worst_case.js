// covers: dyna:mmapds.CuckooFilter
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-cuckoo-filter-damaged-file-worst-case"), M.CuckooFilter, (p) => new M.CuckooFilter({ capacity: 128, path: p }), async (x) => { for (let i = 0; i < 40; i++) x.add("k" + i); });

// covers: dyna:mmapds.LRU
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-lru-damaged-file-worst-case"), M.LRU, (p) => new M.LRU({ capacity: 50, path: p }), async (x) => { for (let i = 0; i < 40; i++) x.set("k" + i, i); });

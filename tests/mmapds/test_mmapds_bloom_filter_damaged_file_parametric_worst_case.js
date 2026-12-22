// covers: dyna:mmapds.BloomFilter
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-bloom-filter-damaged-file-worst-case"), M.BloomFilter, (p) => new M.BloomFilter({ bits: 1024, hashes: 4, path: p }), async (x) => { for (let i = 0; i < 40; i++) x.add("k" + i); });

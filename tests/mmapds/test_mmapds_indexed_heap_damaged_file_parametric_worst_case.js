// covers: dyna:mmapds.IndexedHeap
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-indexed-heap-damaged-file-worst-case"), M.IndexedHeap, (p) => new M.IndexedHeap({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.push(i, (i * 17) % 41); });

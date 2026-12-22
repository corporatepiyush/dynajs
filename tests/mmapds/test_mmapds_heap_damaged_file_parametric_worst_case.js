// covers: dyna:mmapds.Heap
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-heap-damaged-file-worst-case"), M.Heap, (p) => new M.Heap({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.push((i * 17) % 41); });

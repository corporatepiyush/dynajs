// covers: dyna:mmapds.MinMaxHeap
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-min-max-heap-damaged-file-worst-case"), M.MinMaxHeap, (p) => new M.MinMaxHeap({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.push((i * 17) % 41); });

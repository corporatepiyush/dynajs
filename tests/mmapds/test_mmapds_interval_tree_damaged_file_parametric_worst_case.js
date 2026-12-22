// covers: dyna:mmapds.IntervalTree
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-interval-tree-damaged-file-worst-case"), M.IntervalTree, (p) => new M.IntervalTree({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.insert(i, i + 5, i); });

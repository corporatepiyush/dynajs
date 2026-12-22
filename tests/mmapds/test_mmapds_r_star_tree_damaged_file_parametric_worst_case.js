// covers: dyna:mmapds.RStarTree
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-r-star-tree-damaged-file-worst-case"), M.RStarTree, (p) => new M.RStarTree({ dims: 2, path: p }), async (x) => { for (let i = 0; i < 40; i++) x.insert([i, i], [i + 2, i + 2], i); });

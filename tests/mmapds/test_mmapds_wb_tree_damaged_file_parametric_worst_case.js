// covers: dyna:mmapds.WBTree
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-wb-tree-damaged-file-worst-case"), M.WBTree, (p) => new M.WBTree({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.set((i * 17) % 41, i); });

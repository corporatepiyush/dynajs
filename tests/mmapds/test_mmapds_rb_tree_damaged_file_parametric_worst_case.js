// covers: dyna:mmapds.RBTree
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-rb-tree-damaged-file-worst-case"), M.RBTree, (p) => new M.RBTree({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.set((i * 17) % 41, i); });

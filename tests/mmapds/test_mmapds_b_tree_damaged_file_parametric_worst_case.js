// covers: dyna:mmapds.BTree
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-b-tree-damaged-file-worst-case"), M.BTree, (p) => new M.BTree({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.set(i, { v: i }); });

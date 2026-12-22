// covers: dyna:mmapds.SegTree
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-seg-tree-damaged-file-worst-case"), M.SegTree, (p) => new M.SegTree({ size: 40, op: "sum", path: p }), async (x) => { for (let i = 0; i < 40; i++) x.update(i, i); });

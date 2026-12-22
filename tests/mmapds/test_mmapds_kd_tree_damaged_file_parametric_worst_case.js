// covers: dyna:mmapds.KDTree
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-kd-tree-damaged-file-worst-case"), M.KDTree, (p) => new M.KDTree({ points: Array.from({ length: 40 }, (_, i) => [i % 7, i % 11]), path: p }), async (x) => {  });

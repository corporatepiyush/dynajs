// covers: dyna:mmapds.UnionFind
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-union-find-damaged-file-worst-case"), M.UnionFind, (p) => new M.UnionFind({ size: 40, path: p }), async (x) => { for (let i = 0; i < 39; i += 2) x.union(i, i + 1); });

// covers: dyna:mmapds.InvertedIndex
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-inverted-index-damaged-file-worst-case"), M.InvertedIndex, (p) => new M.InvertedIndex({ path: p }), async (x) => { for (let i = 0; i < 20; i++) x.add(i, "alpha beta w" + i); });

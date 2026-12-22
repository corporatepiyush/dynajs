// covers: dyna:mmapds.SortedSet
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-sorted-set-damaged-file-worst-case"), M.SortedSet, (p) => new M.SortedSet({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.add((i * 17) % 41); });

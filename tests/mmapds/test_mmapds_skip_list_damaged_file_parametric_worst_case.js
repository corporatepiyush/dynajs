// covers: dyna:mmapds.SkipList
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-skip-list-damaged-file-worst-case"), M.SkipList, (p) => new M.SkipList({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.set((i * 17) % 41, i); });

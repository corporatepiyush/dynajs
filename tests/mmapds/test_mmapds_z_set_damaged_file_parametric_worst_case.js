// covers: dyna:mmapds.ZSet
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-z-set-damaged-file-worst-case"), M.ZSet, (p) => new M.ZSet({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.add("m" + i, i % 9); });

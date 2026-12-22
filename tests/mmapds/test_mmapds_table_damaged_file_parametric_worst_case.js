// covers: dyna:mmapds.Table
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-table-damaged-file-worst-case"), M.Table, (p) => new M.Table({ path: p }), async (x) => { for (let i = 0; i < 20; i++) x.put("r" + i, "c" + (i % 3), i); });

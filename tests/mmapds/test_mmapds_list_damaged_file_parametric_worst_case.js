// covers: dyna:mmapds.List
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-list-damaged-file-worst-case"), M.List, (p) => new M.List({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.pushBack(i); });

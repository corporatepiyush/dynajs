// covers: dyna:mmapds.Fenwick
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-fenwick-damaged-file-worst-case"), M.Fenwick, (p) => new M.Fenwick({ size: 40, path: p }), async (x) => { for (let i = 0; i < 40; i++) x.update(i, i); });

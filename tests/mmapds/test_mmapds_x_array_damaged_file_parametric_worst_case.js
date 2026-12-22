// covers: dyna:mmapds.XArray
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-x-array-damaged-file-worst-case"), M.XArray, (p) => new M.XArray({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.set(i * 97, i); });

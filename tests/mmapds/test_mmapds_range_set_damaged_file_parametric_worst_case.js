// covers: dyna:mmapds.RangeSet
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-range-set-damaged-file-worst-case"), M.RangeSet, (p) => new M.RangeSet({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.add(i * 4, i * 4 + 1); });

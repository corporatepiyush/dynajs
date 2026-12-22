// covers: dyna:mmapds.HyperLogLog
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-hyper-log-log-damaged-file-worst-case"), M.HyperLogLog, (p) => new M.HyperLogLog({ precision: 10, path: p }), async (x) => { for (let i = 0; i < 200; i++) x.add("k" + i); });

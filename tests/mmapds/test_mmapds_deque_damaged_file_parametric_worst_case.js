// covers: dyna:mmapds.Deque
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-deque-damaged-file-worst-case"), M.Deque, (p) => new M.Deque({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.pushBack(i); });

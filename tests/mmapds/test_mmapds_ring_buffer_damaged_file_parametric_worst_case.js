// covers: dyna:mmapds.RingBuffer
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-ring-buffer-damaged-file-worst-case"), M.RingBuffer, (p) => new M.RingBuffer({ capacity: 16, path: p }), async (x) => { for (let i = 0; i < 40; i++) x.push(i); });

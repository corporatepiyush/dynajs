// covers: dyna:mmapds.CountMinSketch
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-count-min-sketch-damaged-file-worst-case"), M.CountMinSketch, (p) => new M.CountMinSketch({ width: 64, depth: 4, path: p }), async (x) => { for (let i = 0; i < 40; i++) x.add("k" + i); });

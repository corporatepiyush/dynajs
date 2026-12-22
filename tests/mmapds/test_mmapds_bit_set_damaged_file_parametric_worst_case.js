// covers: dyna:mmapds.BitSet
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-bit-set-damaged-file-worst-case"), M.BitSet, (p) => new M.BitSet({ size: 512, path: p }), async (x) => { for (let i = 0; i < 40; i++) x.set(i * 7); });

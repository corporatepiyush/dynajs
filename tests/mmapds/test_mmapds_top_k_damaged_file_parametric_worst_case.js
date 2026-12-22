// covers: dyna:mmapds.TopK
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-top-k-damaged-file-worst-case"), M.TopK, (p) => new M.TopK({ k: 8, path: p }), async (x) => { for (let i = 0; i < 80; i++) x.add("k" + (i % 13)); });

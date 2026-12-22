// covers: dyna:mmapds.ConsistentHash
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-consistent-hash-damaged-file-worst-case"), M.ConsistentHash, (p) => new M.ConsistentHash({ path: p }), async (x) => { for (let i = 0; i < 6; i++) x.addNode("node" + i); });

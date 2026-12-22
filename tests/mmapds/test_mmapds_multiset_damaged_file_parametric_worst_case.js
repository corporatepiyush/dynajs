// covers: dyna:mmapds.Multiset
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-multiset-damaged-file-worst-case"), M.Multiset, (p) => new M.Multiset({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.add("k" + (i % 9)); });

// covers: dyna:mmapds.PatriciaTrie
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-patricia-trie-damaged-file-worst-case"), M.PatriciaTrie, (p) => new M.PatriciaTrie({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.set("key" + i, i); });

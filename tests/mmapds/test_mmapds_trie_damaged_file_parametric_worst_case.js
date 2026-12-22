// covers: dyna:mmapds.Trie
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-trie-damaged-file-worst-case"), M.Trie, (p) => new M.Trie({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.insert("key" + i); });

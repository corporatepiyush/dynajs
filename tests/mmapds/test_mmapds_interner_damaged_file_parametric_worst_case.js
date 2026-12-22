// covers: dyna:mmapds.Interner
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-interner-damaged-file-worst-case"), M.Interner, (p) => new M.Interner({ path: p }), async (x) => { for (let i = 0; i < 40; i++) x.intern("s" + i); });

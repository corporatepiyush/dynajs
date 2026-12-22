// covers: dyna:mmapds.TDigest
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-t-digest-damaged-file-worst-case"), M.TDigest, (p) => new M.TDigest({ compression: 50, path: p }), async (x) => { for (let i = 0; i < 400; i++) x.add(i % 37); });

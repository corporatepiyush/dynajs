// covers: dyna:mmapds.SuffixArray
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-suffix-array-damaged-file-worst-case"), M.SuffixArray, (p) => new M.SuffixArray({ text: "the quick brown fox jumps over the lazy dog ".repeat(4), path: p }), async (x) => {  });

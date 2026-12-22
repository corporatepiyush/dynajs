// covers: dyna:mmapds.CSRGraph
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-csr-graph-damaged-file-worst-case"), M.CSRGraph, (p) => new M.CSRGraph({ nodes: 20, edges: Array.from({ length: 40 }, (_, i) => [i % 20, (i * 7) % 20, 1]), path: p }), async (x) => {  });

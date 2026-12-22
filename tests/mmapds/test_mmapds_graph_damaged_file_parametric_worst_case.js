// covers: dyna:mmapds.Graph
import { suite } from "../lib/kit.js";
import { damagedFile } from "./damaged_file.js";
import * as M from "dyna:mmapds";

await damagedFile(suite("mmapds-graph-damaged-file-worst-case"), M.Graph, (p) => new M.Graph({ path: p }), async (x) => { for (let i = 0; i < 20; i++) x.addNode(); for (let i = 0; i < 19; i++) x.addEdge(i, i + 1); });

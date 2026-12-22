// covers: dyna:vec.VectorIndex.load
import { suite } from "../lib/kit.js";
import { damagedFiles } from "../lib/damaged_files.js";
import * as M from "dyna:vec";
import * as F from "dyna:file";

await damagedFiles(suite("vec-vector-index-load-damaged-file-worst-case"),
    async (p) => { const x = new M.VectorIndex({ dims: 4 }); await x.add(Uint32Array.from({ length: 40 }, (_, i) => i + 1), Float32Array.from({ length: 160 }, (_, i) => (i % 13) / 7)); x.save(new F.Path(p)); x.close(); },
    async (p) => { const x = M.VectorIndex.load(new F.Path(p)); try { await x.search(new Float32Array(4).fill(0.5), 5); x.has(3); x.remove(Uint32Array.of(3)); } finally { x.close(); } },
    { name: "VectorIndex.load" });

// covers: dyna:nlp.MinHashLSH.load
import { suite } from "../lib/kit.js";
import { damagedFiles } from "../lib/damaged_files.js";
import * as M from "dyna:nlp";
import * as F from "dyna:file";

await damagedFiles(suite("nlp-min-hash-lsh-load-damaged-file-worst-case"),
    async (p) => { const l = new M.MinHashLSH({ numHashes: 16, bands: 4, rows: 4 }); for (let i = 1; i <= 20; i++) l.add(i, M.minHash("document number " + i, { numHashes: 16 })); l.save(new F.Path(p)); l.close(); },
    async (p) => { const l = M.MinHashLSH.load(new F.Path(p)); try { l.query(M.minHash("document number 3", { numHashes: 16 })); l.has(3); l.remove(3); } finally { l.close(); } },
    { name: "MinHashLSH.load" });

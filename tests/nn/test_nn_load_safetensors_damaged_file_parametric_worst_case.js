// covers: dyna:nn.loadSafetensors
import { suite } from "../lib/kit.js";
import { damagedFiles } from "../lib/damaged_files.js";
import { safetensorsBytes } from "../lib/nn-fixture.js";
import * as M from "dyna:nn";
import * as F from "dyna:file";

await damagedFiles(suite("nn-load-safetensors-damaged-file-worst-case"),
    async (p) => F.writeFile(p, safetensorsBytes({ a: { shape: [2, 3], data: new Float32Array(6) }, b: { shape: [4], data: new Float32Array(4) } }, { note: "n" })),
    async (p) => { const s = await M.loadSafetensors(p); try { s.has("a"); s.info("a"); s.tensors(); } finally { s.close(); } },
    { name: "loadSafetensors" });

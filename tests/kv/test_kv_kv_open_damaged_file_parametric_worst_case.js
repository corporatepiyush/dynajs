// covers: dyna:kv.KV.open
import { suite } from "../lib/kit.js";
import { damagedFiles } from "../lib/damaged_files.js";
import * as M from "dyna:kv";
import * as F from "dyna:file";

await damagedFiles(suite("kv-kv-open-damaged-file-worst-case"),
    async (p) => { F.makeDir(p); const d = await M.KV.open({ path: p }); for (let i = 0; i < 40; i++) await d.put("k" + i, "value " + i); await d.persist(); await d.close(); },
    async (p) => { const d = await M.KV.open({ path: p }); try { await d.get("k3"); await d.scan({ limit: 10 }); await d.put("z", "1"); } finally { await d.close(); } },
    { name: "KV.open", effort: 0.2 });

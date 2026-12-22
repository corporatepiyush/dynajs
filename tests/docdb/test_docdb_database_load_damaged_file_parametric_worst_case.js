// covers: dyna:docdb.Database.load
import { suite } from "../lib/kit.js";
import { damagedFiles } from "../lib/damaged_files.js";
import * as M from "dyna:docdb";

await damagedFiles(suite("docdb-database-load-damaged-file-worst-case"),
    async (p) => { const d = new M.Database({ name: "d" }); const c = d.createCollection("c"); for (let i = 0; i < 20; i++) c.insertOne({ _id: i, s: "x".repeat(i), n: [i, { m: i }] }); await d.persist(p); d.close(); },
    async (p) => { const d = new M.Database({ name: "d" }); try { await d.load(p); const c = d.collection("c"); c.find({}); c.insertOne({ _id: 999 }); } finally { d.close(); } },
    { name: "Database.load" });

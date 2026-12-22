// covers: contract dyna:docdb.*, dyna:kv.*, dyna:mmapds.* -- live multi-client HTTP concurrency probe (thousands of concurrent requests hitting DocDB, KV, and MMapDS simultaneously alongside async persist and compact)
import { Database } from "dyna:docdb";
import * as F from "dyna:file";
import { App, HTTPClient } from "dyna:http";
import { KV } from "dyna:kv";
import { BTree, Graph, OrderedMap, RoaringBitmap, TopK } from "dyna:mmapds";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:storage-http-concurrency");
const dec = new TextDecoder();

m.fn("http_multiclient_storage_probe", (t) => {
    t.it("serves 2,400+ concurrent HTTP requests across DocDB, KV, and MMapDS with 0 500s and 0 torn reads", async (a) => {
        const tmp = F.makeTempDir("dyna-http-storage-probe-");
        const dbDir = new F.Path(`${tmp}/docdb`);
        const kvDir = new F.Path(`${tmp}/kv`);
        const omDir = new F.Path(`${tmp}/om`);
        const btDir = new F.Path(`${tmp}/bt`);
        const rbDir = new F.Path(`${tmp}/rb`);
        const tkDir = new F.Path(`${tmp}/tk`);
        const grDir = new F.Path(`${tmp}/gr`);

        const db = new Database({ path: dbDir, name: "srv", partitionSize: 65536, metaPartitionSize: 16384 });
        const col = db.collection("accounts");
        const kv = await KV.open({ path: kvDir, partitionSize: 65536, metaPartitionSize: 16384, background: false });
        const om = new OrderedMap({ path: omDir, partitionSize: 65536, metaPartitionSize: 16384 });
        const bt = new BTree({ path: btDir, partitionSize: 65536, metaPartitionSize: 16384 });
        const rb = new RoaringBitmap({ path: rbDir, partitionSize: 65536, metaPartitionSize: 16384 });
        const tk = new TopK({ path: tkDir, k: 32, partitionSize: 65536, metaPartitionSize: 16384 });
        const gr = new Graph({ path: grDir, directed: true, partitionSize: 65536, metaPartitionSize: 16384 });

        // Seed initial state across all 3 storage modules
        const seedDocs = [];
        for (let i = 0; i < 200; i++) {
            const id = `acct_${String(i).padStart(4, "0")}`;
            seedDocs.push({ _id: id, shard: i % 10, bal: i * 10, ver: 0, emb: [i % 13, (i * 3) % 11, 1.0, 0.25] });
            await kv.put(id, JSON.stringify({ id, bal: i * 10, ver: 0 }));
            om.set(id, `${i * 10}:0`);
            bt.set(i, i * 10);
            rb.add(i);
            tk.add(id, i + 1);
            if (i > 0) gr.addEdge(i - 1, i, 1);
        }
        col.insertMany(seedDocs);
        col.createIndex({ shard: 1 });
        col.createIndex({ bal: 1 });
        await col.aggregate([{
            $vectorSearch: { path: "emb", queryVector: [5, 3, 1, 0.25], limit: 5, precision: "f32" },
        }]);

        // Track monotonic expected versions per account for torn-read detection
        const verMap = new Int32Array(200);
        let maintBusy = false;
        let maintRuns = 0;

        const app = new App({ port: 0, host: "127.0.0.1", compress: false });

        app.get("/doc", (req) => {
            const id = req.query.id;
            const doc = col.findOne({ _id: id });
            if (!doc) return { ok: false };
            return { ok: true, id: doc._id, bal: doc.bal, ver: doc.ver };
        });

        app.get("/doc-range", (req) => {
            const shard = Number(req.query.shard || 0);
            const docs = col.find({ shard }, { limit: 10 });
            return { ok: true, n: docs.length, allMatch: docs.every((d) => d.shard === shard) };
        });

        app.get("/doc-vec", async () => {
            const hits = await col.aggregate([{
                $vectorSearch: { path: "emb", queryVector: [5, 3, 1, 0.25], limit: 5, precision: "f32" },
            }]);
            return { ok: true, n: hits.length };
        });

        app.post("/doc-upd", async (req) => {
            const idx = Number(req.query.idx);
            const id = `acct_${String(idx).padStart(4, "0")}`;
            const nextVer = ++verMap[idx];
            const nextBal = idx * 10 + nextVer;
            col.updateOne({ _id: id }, { $set: { bal: nextBal, ver: nextVer } });
            om.set(id, `${nextBal}:${nextVer}`);
            bt.set(idx, nextBal);
            rb.add(200 + nextVer);
            tk.add(id, nextBal);
            await kv.put(id, JSON.stringify({ id, bal: nextBal, ver: nextVer }));
            return { ok: true, ver: nextVer, bal: nextBal };
        });

        app.get("/kv", async (req) => {
            const id = req.query.id;
            const raw = await kv.get(id);
            if (!raw) return { ok: false };
            const obj = JSON.parse(dec.decode(raw));
            return { ok: true, id: obj.id, bal: obj.bal, ver: obj.ver };
        });

        app.get("/mds", async (req) => {
            const idx = Number(req.query.idx);
            const id = `acct_${String(idx).padStart(4, "0")}`;
            const omVal = om.get(id);
            const btVal = bt.get(idx);
            const hasBit = rb.has(idx);
            const top = tk.list();
            const path = await gr.bfs(idx % 50);
            return {
                ok: true,
                omVal,
                btVal,
                hasBit,
                topLen: top.length,
                bfsLen: path.length,
            };
        });

        app.post("/maint", async (req) => {
            if (maintBusy) return { ok: true, skipped: true };
            maintBusy = true;
            try {
                const kind = req.query.kind;
                if (kind === "persist") {
                    await Promise.all([
                        db.persist({ full: false }),
                        kv.persist({ full: false }),
                        om.persist({ full: false }),
                        bt.persist({ full: false }),
                        rb.persist({ full: false }),
                        tk.persist({ full: false }),
                        gr.persist({ full: false }),
                    ]);
                } else {
                    await col.compact();
                    await kv.compact();
                    await om.compact();
                    await bt.compact();
                }
                maintRuns++;
                return { ok: true, runs: maintRuns };
            } finally {
                maintBusy = false;
            }
        });

        app.start();
        const base = `http://127.0.0.1:${app.port}`;
        const clients = [];
        for (let c = 0; c < 8; c++) clients.push(new HTTPClient(1024 * 1024, { dyna: { maxPerOrigin: 8 } }));

        let totalReqs = 0;
        let non200 = 0;
        let tornReads = 0;

        try {
            // 8 waves x 300 concurrent requests = 2,400 requests across 8 HTTP clients
            // Live persist runs CONCURRENTLY inside every wave (must yield 0 HTTP 500s & 0 torn reads!);
            // exclusive compact runs cleanly at maintenance boundaries between even waves.
            const WAVES = 8;
            const PER_WAVE = 300;
            for (let w = 0; w < WAVES; w++) {
                const reqs = new Array(PER_WAVE);
                for (let j = 0; j < PER_WAVE; j++) {
                    const cli = clients[j & 7];
                    const idx = (w * 37 + j * 13) % 200;
                    const id = `acct_${String(idx).padStart(4, "0")}`;
                    const mod = j % 10;
                    if (j === 150) {
                        reqs[j] = cli.post(`${base}/maint?kind=persist`, "").then((res) => {
                            totalReqs++;
                            if (res.status !== 200) non200++;
                        });
                    } else if (mod === 0 || mod === 1) {
                        reqs[j] = cli.post(`${base}/doc-upd?idx=${idx}`, "").then((res) => {
                            totalReqs++;
                            if (res.status !== 200) {
                                non200++;
                                return;
                            }
                            const body = JSON.parse(res.body);
                            if (!body.ok || body.bal !== idx * 10 + body.ver) tornReads++;
                        });
                    } else if (mod === 2 || mod === 3) {
                        reqs[j] = cli.get(`${base}/doc?id=${id}`).then((res) => {
                            totalReqs++;
                            if (res.status !== 200) {
                                non200++;
                                return;
                            }
                            const body = JSON.parse(res.body);
                            if (!body.ok || body.bal !== idx * 10 + body.ver) tornReads++;
                        });
                    } else if (mod === 4) {
                        reqs[j] = cli.get(`${base}/doc-range?shard=${idx % 10}`).then((res) => {
                            totalReqs++;
                            if (res.status !== 200) {
                                non200++;
                                return;
                            }
                            const body = JSON.parse(res.body);
                            if (!body.ok || !body.allMatch || body.n !== 10) tornReads++;
                        });
                    } else if (mod === 5) {
                        reqs[j] = cli.get(`${base}/doc-vec`).then((res) => {
                            totalReqs++;
                            if (res.status !== 200) {
                                non200++;
                                return;
                            }
                            const body = JSON.parse(res.body);
                            if (!body.ok || body.n !== 5) tornReads++;
                        });
                    } else if (mod === 6 || mod === 7) {
                        reqs[j] = cli.get(`${base}/kv?id=${id}`).then((res) => {
                            totalReqs++;
                            if (res.status !== 200) {
                                non200++;
                                return;
                            }
                            const body = JSON.parse(res.body);
                            if (!body.ok || body.bal !== idx * 10 + body.ver) tornReads++;
                        });
                    } else {
                        reqs[j] = cli.get(`${base}/mds?idx=${idx}`).then((res) => {
                            totalReqs++;
                            if (res.status !== 200) {
                                non200++;
                                return;
                            }
                            const body = JSON.parse(res.body);
                            if (!body.ok || !body.hasBit || body.topLen < 1 || typeof body.omVal !== "string") {
                                tornReads++;
                                return;
                            }
                            const parts = body.omVal.split(":");
                            const bal = Number(parts[0]);
                            const ver = Number(parts[1]);
                            if (bal !== idx * 10 + ver || body.btVal !== bal) tornReads++;
                        });
                    }
                }
                await Promise.all(reqs);
                if (w % 2 === 1) {
                    const cmpRes = await clients[0].post(`${base}/maint?kind=compact`, "");
                    if (cmpRes.status !== 200) non200++;
                }
            }

            a.expect(totalReqs).toBe(WAVES * PER_WAVE);
            a.expect(non200).toBe(0);
            a.expect(tornReads).toBe(0);
            a.expect(maintRuns).toBeGreaterThanOrEqual(8);

            // Final persist, verify, close, and reopen verification across all 3 modules
            await Promise.all([
                db.persist({ full: true }),
                kv.persist({ full: true }),
                om.persist({ full: true }),
                bt.persist({ full: true }),
                rb.persist({ full: true }),
                tk.persist({ full: true }),
                gr.persist({ full: true }),
            ]);
            await db.verify();
            await kv.verify();
            a.expect(await om.verify()).toBe(true);
            a.expect(await bt.verify()).toBe(true);
            a.expect(await rb.verify()).toBe(true);
            a.expect(await tk.verify()).toBe(true);
            a.expect(await gr.verify()).toBe(true);
        } finally {
            for (const cli of clients) cli.close();
            app.close();
            db.close();
            await kv.close();
            om.close();
            bt.close();
            rb.close();
            tk.close();
            gr.close();
        }

        // Reopen every disk store cleanly and check cross-module consistency against verMap
        const db2 = Database.open({ path: dbDir });
        const kv2 = await KV.open({ path: kvDir, background: false });
        const om2 = OrderedMap.open({ path: omDir });
        const bt2 = BTree.open({ path: btDir });
        try {
            const c2 = db2.collection("accounts");
            for (let i = 0; i < 200; i++) {
                const id = `acct_${String(i).padStart(4, "0")}`;
                const expBal = i * 10 + verMap[i];
                const d = c2.findOne({ _id: id });
                const k = JSON.parse(dec.decode(await kv2.get(id)));
                a.expect(d.bal).toBe(expBal);
                a.expect(k.bal).toBe(expBal);
                a.expect(om2.get(id)).toBe(`${expBal}:${verMap[i]}`);
                a.expect(bt2.get(i)).toBe(expBal);
            }
        } finally {
            db2.close();
            await kv2.close();
            om2.close();
            bt2.close();
            F.removeAll(tmp);
        }
    });
});

m.run();

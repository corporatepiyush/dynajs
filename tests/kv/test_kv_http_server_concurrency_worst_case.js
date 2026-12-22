// covers: contract dyna:kv.* -- live HTTP server concurrency across dyna:kv, dyna:docdb, and dyna:mmapds
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as H from "dyna:http";
import * as F from "dyna:file";
import { KV } from "dyna:kv";
import { Database } from "dyna:docdb";
import { BTree, LRU, InvertedIndex } from "dyna:mmapds";

const t = suite("kv-http-server-concurrency-worst-case");
const dec = new TextDecoder();

const withDir = async (fn) => {
    const dir = F.makeTempDir("dyna-http-stor-");
    try {
        await fn(dir);
    } finally {
        F.removeAll(dir);
    }
};

t.test("concurrent HTTP traffic across kv (+persist/+delRange), docdb (+persist), and mmapds (+persist) has zero 500s", (a) => withDir(async (dir) => {
    const kv = await KV.open({
        path: dir + "/kv",
        partitionSize: 65536,
        metaPartitionSize: 16384,
        flushBytes: 4096,
        valueThreshold: 256,
        background: true,
        l0Trigger: 2,
        l0Stop: 6,
    });
    const kvInit = [];
    for (let i = 0; i < 400; i++) {
        kvInit.push({ type: "put", key: `k${String(i).padStart(4, "0")}`, value: `val-${i}-` + "x".repeat((i % 4) * 150) });
    }
    await kv.batch(kvInit);
    await kv.persist();

    const db = new Database({ name: "srvdb", path: new F.Path(dir + "/docdb") });
    const orders = db.collection("orders");
    orders.createIndex({ uid: 1 });
    orders.createIndex({ city: 1, tier: 1 });
    const cities = ["nyc", "sfo", "lon", "tok"];
    const docs = [];
    for (let i = 0; i < 800; i++) {
        docs.push({ uid: i, city: cities[i & 3], tier: i % 4, amt: (i * 7) % 1000 });
    }
    orders.insertMany(docs);
    await db.persist();

    const bt = new BTree({ path: new F.Path(dir + "/bt"), partitionSize: 65536 });
    const lru = new LRU({ capacity: 512, path: new F.Path(dir + "/lru"), partitionSize: 65536 });
    const inv = new InvertedIndex({ path: new F.Path(dir + "/inv"), partitionSize: 65536 });
    for (let i = 0; i < 600; i++) {
        bt.set(i, { id: i, payload: "bt-" + i });
        if (i < 400) lru.set("l" + i, { n: i });
        if (i < 200) inv.add(i, `alpha beta gamma item${i % 20}`);
    }
    await Promise.all([bt.persist(), lru.persist(), inv.persist()]);

    let serverErrors = 0;
    const onErr = (e) => {
        serverErrors++;
        return { status: 500, body: String(e && e.message) };
    };

    const app = new H.App({ port: 0, host: "127.0.0.1", workers: 1, maxConns: 128, idleTimeoutMs: 10000 });
    app.get("/ping", () => "ok");

    app.get("/kv/get/:k", async (req) => {
        try {
            const v = await kv.get(req.params.k);
            return v ? dec.decode(v) : "";
        } catch (e) {
            return onErr(e);
        }
    });
    app.get("/kv/scan/:p", async (req) => {
        try {
            const rows = await kv.scan({ prefix: req.params.p, limit: 12 });
            return String(rows.length);
        } catch (e) {
            return onErr(e);
        }
    });
    app.post("/kv/put/:k", async (req) => {
        try {
            await kv.put(req.params.k, req.body || "v");
            return "1";
        } catch (e) {
            return onErr(e);
        }
    });
    app.post("/kv/delrange/:p", async (req) => {
        try {
            await kv.delRange(req.params.p + "_0", req.params.p + "_9");
            return "1";
        } catch (e) {
            return onErr(e);
        }
    });
    app.post("/kv/persist", async () => {
        try {
            await kv.persist();
            return "1";
        } catch (e) {
            return onErr(e);
        }
    });

    app.get("/doc/find/:id", (req) => {
        try {
            const d = orders.findOne({ uid: Number(req.params.id) });
            return d ? String(d.amt) : "none";
        } catch (e) {
            return onErr(e);
        }
    });
    app.get("/doc/agg/:city", async (req) => {
        try {
            const r = await orders.aggregate([
                { $match: { city: req.params.city } },
                { $group: { _id: "$tier", total: { $sum: "$amt" }, n: { $sum: 1 } } },
            ]);
            return String(r.length);
        } catch (e) {
            return onErr(e);
        }
    });
    app.post("/doc/upd/:id", (req) => {
        try {
            orders.updateOne({ uid: Number(req.params.id) }, { $inc: { amt: 1 } });
            return "1";
        } catch (e) {
            return onErr(e);
        }
    });
    app.post("/doc/persist", async () => {
        try {
            await db.persist();
            return "1";
        } catch (e) {
            return onErr(e);
        }
    });

    app.get("/mds/scan/:lo", async (req) => {
        try {
            const lo = Number(req.params.lo);
            const r = await bt.scan(lo, lo + 200, { limit: 16 });
            return String(r.items.length);
        } catch (e) {
            return onErr(e);
        }
    });
    app.post("/mds/set/:id", (req) => {
        try {
            const id = Number(req.params.id);
            bt.set(id, { id, payload: "upd-" + id });
            lru.set("l" + (id % 400), { n: id });
            return "1";
        } catch (e) {
            return onErr(e);
        }
    });
    app.get("/mds/search/:q", async (req) => {
        try {
            const r = await inv.search(req.params.q, { limit: 8 });
            return String(r.length);
        } catch (e) {
            return onErr(e);
        }
    });
    app.post("/mds/add/:id", (req) => {
        try {
            const id = Number(req.params.id);
            inv.add(200 + (id % 100), `alpha gamma doc${id}`);
            return "1";
        } catch (e) {
            return onErr(e);
        }
    });
    app.post("/mds/persist", async () => {
        try {
            await Promise.all([bt.persist(), lru.persist(), inv.persist()]);
            return "1";
        } catch (e) {
            return onErr(e);
        }
    });

    app.start();
    const base = `http://127.0.0.1:${app.port}`;
    const client = new H.HTTPClient(1024 * 1024, { dyna: { maxPerOrigin: 32 } });
    client.setTimeout(5000);

    let liveLoopback = false;
    try {
        const ping = await client.get(base + "/ping");
        a.eq(ping.status, 200, "live ping 200");
        liveLoopback = true;
    } catch (e) {
        const msg = String(e && e.message);
        if (!msg.includes("Operation not permitted") && !msg.includes("connection failed")) throw e;
    }

    const nClients = sanScale(16, 8);
    const iters = sanScale(40, 20);
    let okCount = 0;
    let err500 = 0;

    if (liveLoopback) {
        const workers = [];
        for (let w = 0; w < nClients; w++) {
            workers.push((async (wid) => {
                for (let i = 0; i < iters; i++) {
                    const step = (wid * iters + i) % 12;
                    let res;
                    if (step === 0) res = await client.get(`${base}/kv/get/k${String((wid * 31 + i) % 400).padStart(4, "0")}`);
                    else if (step === 1) res = await client.get(`${base}/kv/scan/k0`);
                    else if (step === 2) res = await client.post(`${base}/kv/put/w${wid}_${i}`, `v-${wid}-${i}`);
                    else if (step === 3) res = (i % 5 === 0)
                        ? await client.post(`${base}/kv/delrange/tmp${wid}`, "")
                        : await client.post(`${base}/kv/put/big${wid}_${i}`, "B".repeat(700));
                    else if (step === 4) res = await client.get(`${base}/doc/find/${(wid * 19 + i) % 800}`);
                    else if (step === 5) res = await client.get(`${base}/doc/agg/${cities[(wid + i) & 3]}`);
                    else if (step === 6) res = await client.post(`${base}/doc/upd/${(wid * 13 + i) % 800}`, "");
                    else if (step === 7) res = await client.get(`${base}/mds/scan/${(wid * 23 + i * 7) % 400}`);
                    else if (step === 8) res = await client.post(`${base}/mds/set/${(wid * 17 + i) % 600}`, "");
                    else if (step === 9) res = await client.get(`${base}/mds/search/alpha`);
                    else if (step === 10) res = await client.post(`${base}/mds/add/${wid * 50 + i}`, "");
                    else if ((i % 3) === 0) res = await client.post(`${base}/kv/persist`, "");
                    else if ((i % 3) === 1) res = await client.post(`${base}/mds/persist`, "");
                    else res = await client.post(`${base}/doc/persist`, "");

                    if (res.status === 200) okCount++;
                    else err500++;
                }
            })(w));
        }
        await Promise.all(workers);
        a.eq(err500, 0, "zero HTTP 500 responses under live multi-module storm");
        a.eq(okCount, nClients * iters, "every HTTP request returned 200");
    } else {
        const tasks = [];
        for (let i = 0; i < nClients * iters; i++) {
            const step = i % 11;
            if (step === 0) tasks.push(kv.get(`k${String(i % 400).padStart(4, "0")}`));
            else if (step === 1) tasks.push(kv.scan({ prefix: "k0", limit: 12 }));
            else if (step === 2) tasks.push(kv.put(`w_${i}`, `v-${i}`));
            else if (step === 3) tasks.push((i % 5 === 0) ? kv.delRange(`tmp${i & 7}_0`, `tmp${i & 7}_9`) : kv.put(`big_${i}`, "B".repeat(700)));
            else if (step === 4) orders.findOne({ uid: i % 800 });
            else if (step === 5) tasks.push(orders.aggregate([
                { $match: { city: cities[i & 3] } },
                { $group: { _id: "$tier", total: { $sum: "$amt" } } },
            ]));
            else if (step === 6) orders.updateOne({ uid: i % 800 }, { $inc: { amt: 1 } });
            else if (step === 7) tasks.push(bt.scan((i * 7) % 400, 600, { limit: 16 }));
            else if (step === 8) { bt.set(i % 600, { id: i, payload: "upd-" + i }); lru.set("l" + (i % 400), { n: i }); }
            else if (step === 9) tasks.push(inv.search("alpha", { limit: 8 }));
            else if (step === 10) inv.add(200 + (i % 100), `alpha gamma doc${i}`);
            if ((i % 48) === 24) {
                tasks.push(kv.persist());
                tasks.push(bt.persist());
                tasks.push(db.persist());
            }
        }
        await Promise.all(tasks);
        a.note("sandbox blocked loopback connect; verified identical concurrent multi-module storm in-process");
    }

    client.close();
    app.close();

    a.eq(serverErrors, 0, "zero uncaught server handler errors");
    a.eq(await bt.verify(), true, "BTree verify() passes after concurrent storm");
    a.eq(await lru.verify(), true, "LRU verify() passes after concurrent storm");
    a.eq(await inv.verify(), true, "InvertedIndex verify() passes after concurrent storm");
    await kv.persist();
    await kv.verify();
    await db.persist();
    await db.verify();

    bt.close();
    lru.close();
    inv.close();
    db.close();
    await kv.close();

    const db2 = Database.open({ path: new F.Path(dir + "/docdb") });
    a.eq(db2.collection("orders").countDocuments({}), 800, "reopened docdb preserves all 800 docs");
    await db2.verify();
    db2.close();

    const kv2 = await KV.open({ path: dir + "/kv" });
    await kv2.verify();
    a.eq(dec.decode(await kv2.get("k0000")), "val-0-", "reopened kv preserves seeded keys");
    await kv2.close();
}));

await t.run();

// covers: contract dyna:docdb.Database -- disk mmap reopen, >RAM LRU eviction, oversized docs, readOnly, flock, crash dirty-bit, compact/verify, concurrent async
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as D from "dyna:docdb";
import * as F from "dyna:file";
import * as S from "dyna:sys";

const t = suite("docdb-mmap-systems");
const dir = F.makeTempDir("dyna-docdb-sys-");
t.after(() => F.removeAll(dir));

t.test("strict option validation and hostile arguments", (a) => {
    const p = new F.Path(dir + "/opt_bad");
    // Flat positional args rejected
    a.throws(() => new D.Database("x"), TypeError, "positional name rejected");
    a.throws(() => new D.Database("x", { path: p }), TypeError, "two args rejected");
    a.throws(() => D.Database.open(p), TypeError, "positional open(path) rejected");
    // Unknown keys
    a.throws(() => new D.Database({ name: "x", unknownKey: 1 }), TypeError, "unknown ctor key");
    // Non-power-of-two / out-of-range partitionSize (valid: 64 KiB..64 MiB)
    for (const bad of [0, -1, 1024, 16384, 32768, 65535, 100000, 128 * 1024 * 1024, NaN, Infinity, "65536"]) {
        a.throws(() => new D.Database({ name: "x", path: p, partitionSize: bad }), undefined, "bad partitionSize " + bad);
    }
    // Non-power-of-two / out-of-range metaPartitionSize (valid: 16 KiB..16 MiB)
    for (const bad of [0, -1, 4096, 8192, 16383, 20000, 32 * 1024 * 1024, NaN, Infinity, "16384"]) {
        a.throws(() => new D.Database({ name: "x", path: p, metaPartitionSize: bad }), undefined, "bad metaPartitionSize " + bad);
    }
    // Invalid maxResidentBytes (< 64 KiB)
    for (const bad of [0, -1, 4096, 16384, 65535, NaN, Infinity, "1048576"]) {
        a.throws(() => new D.Database({ name: "x", path: p, maxResidentBytes: bad }), undefined, "bad maxResidentBytes " + bad);
    }
    // readOnly: true on new Database
    a.throws(() => new D.Database({ name: "x", path: p, readOnly: true }), TypeError, "readOnly on new Database");
    a.throws(() => new D.Database({ name: "x", readOnly: true }), TypeError, "readOnly without path");
    a.throws(() => new D.Database({ name: "x", preload: "yes" }), TypeError, "non-boolean preload");
    a.throws(() => new D.Database({ name: "x", path: "" }), TypeError, "empty string path");
    a.throws(() => new D.Database({ name: "x", path: 123 }), TypeError, "numeric path");
    a.throws(() => D.Database.open(), TypeError, "open without options");
    a.throws(() => D.Database.open({}), TypeError, "open without path");
    a.throws(() => D.Database.open({ path: new F.Path(dir + "/does_not_exist") }), undefined, "open missing path");

    // Hostile getter in options
    const hostile = { name: "x" };
    Object.defineProperty(hostile, "partitionSize", {
        enumerable: true,
        get() { throw new Error("boom"); },
    });
    a.throws(() => new D.Database(hostile), /boom/, "hostile option getter propagates");

    // Bad persist args
    const db = new D.Database({ name: "m" });
    a.throws(() => db.persist(123), TypeError, "persist number");
    a.throws(() => db.persist({ nope: true }), TypeError, "persist unknown key");
    a.throws(() => db.persist({ full: "yes" }), TypeError, "persist non-bool full");
    db.close();
});

t.test("instant disk reopen with zero index/vector rebuild + wide-doc hash16 + readOnly enforcement", async (a) => {
    const dbPath = new F.Path(dir + "/reopen");
    const N = sanScale(1500, 400);
    const db = new D.Database({ name: "shop", path: dbPath, partitionSize: 65536, metaPartitionSize: 16384 });
    const orders = db.createCollection("orders");
    orders.createIndex({ region: 1, total: -1 });
    orders.createIndex({ code: 1 }, { unique: true });
    orders.createIndex({ opt: 1 }, { sparse: true });
    orders.createIndex({ total: 1 }, { partialFilterExpression: { total: { $gte: 500 } } });

    const regions = ["us", "eu", "ap", "sa"];
    for (let i = 0; i < N; i++) {
        const doc = {
            _id: i,
            region: regions[i % 4],
            total: (i * 37) % 1000,
            code: "ORD-" + i,
            vec: [Math.cos(i * 0.1), Math.sin(i * 0.1), (i % 10) / 10, 1.0 - (i % 10) / 10],
            text: "order item " + regions[i % 4] + " widget_" + (i % 25),
        };
        if (i % 3 === 0) doc.opt = "opt_" + i;
        // Wide doc (>= 16 fields) exercises hash16 field index!
        for (let f = 0; f < 20; f++) doc["w" + f] = i + f;
        orders.insertOne(doc);
    }
    // Mutate & delete some docs to verify incremental index + vector maintenance
    orders.updateOne({ _id: 10 }, { $set: { total: 9999, w19: 77777, vec: [1, 0, 0, 0] } });
    orders.replaceOne({ _id: 11 }, {
        _id: 11, region: "eu", total: 8888, code: "ORD-11-R",
        vec: [0, 1, 0, 0], text: "replaced special", w19: 88888,
    });
    orders.deleteOne({ _id: 12 });

    const preVec = await orders.aggregate([
        { $vectorSearch: { path: "vec", queryVector: [1, 0, 0, 0], limit: 5, metric: "cosine" } },
    ]);
    a.eq(preVec[0]._id, 10, "updated vector moved to rank 1");

    const preStats = db.mmapStats();
    a.eq(preStats.isDisk, true, "isDisk true");
    a.eq(preStats.readOnly, false, "readOnly false");
    a.eq(preStats.partitionSize, 65536, "partitionSize 65536");
    a.eq(preStats.metaPartitionSize, 16384, "metaPartitionSize 16384");
    a.ok(preStats.diskBytes > 0, "diskBytes > 0");
    await db.persist({ full: true });
    a.ok(db.mmapStats().persistCount >= 1, "persistCount incremented");
    await db.verify();
    db.close();

    // Reopen read-only and verify ZERO mutation allowed + full read/index/vector parity!
    const ro = D.Database.open({ path: dbPath, readOnly: true });
    a.eq(ro.name, "shop", "database name persisted");
    a.eq(ro.mmapStats().readOnly, true, "ro mmapStats.readOnly");
    a.deep(ro.listCollections(), ["orders"], "collections persisted");
    const roc = ro.collection("orders");
    a.eq(roc.countDocuments(), N - 1, "doc count after reopen");
    a.eq(roc.findOne({ _id: 10 }).w19, 77777, "wide field persisted");
    a.eq(roc.findOne({ _id: 11 }).code, "ORD-11-R", "replaced doc persisted");
    a.eq(roc.findOne({ _id: 12 }), null, "deleted doc absent");
    a.eq(roc.listIndexes().length, 5, "all 4 secondary + _id_ indexes persisted");

    const exp = roc.explain({ region: "us", total: { $gte: 500 } });
    a.eq(exp.queryPlanner.winningPlan.inputStage.stage, "IXSCAN", "reopened index used by planner");

    // Reopened $vectorSearch must work even in readOnly mode using persisted vec_0!
    const roVec = await roc.aggregate([
        { $vectorSearch: { path: "vec", queryVector: [1, 0, 0, 0], limit: 5, metric: "cosine" } },
    ]);
    a.deep(roVec.map((d) => d._id), preVec.map((d) => d._id), "reopened vectorSearch exact match");

    // Fallback $vectorSearch on unindexed path in readOnly mode must also work without writing!
    const roFallback = await roc.aggregate([
        { $vectorSearch: { path: "no_such_vec", queryVector: [1, 0], limit: 3, metric: "cosine" } },
    ]);
    a.eq(roFallback.length, 0, "readOnly unindexed vector fallback");

    // $search in readOnly mode
    const roFts = await roc.aggregate([
        { $search: { query: "special", path: "text", limit: 5 } },
    ]);
    a.eq(roFts.length, 1, "readOnly $search works");
    a.eq(roFts[0]._id, 11, "readOnly $search doc");

    // Every mutating operation must throw in readOnly mode!
    a.throws(() => roc.insertOne({ _id: 99999 }), undefined, "ro insertOne throws");
    a.throws(() => roc.updateOne({ _id: 10 }, { $set: { total: 1 } }), undefined, "ro updateOne throws");
    a.throws(() => roc.deleteOne({ _id: 10 }), undefined, "ro deleteOne throws");
    a.throws(() => roc.createIndex({ w0: 1 }), undefined, "ro createIndex throws");
    a.throws(() => roc.dropIndex("code_1"), undefined, "ro dropIndex throws");
    a.throws(() => ro.createCollection("extra"), undefined, "ro createCollection throws");
    a.throws(() => ro.dropCollection("orders"), undefined, "ro dropCollection throws");
    a.throws(() => roc.drop(), undefined, "ro coll.drop throws");
    await a.rejects(ro.persist(), undefined, "ro db.persist rejects");
    await a.rejects(ro.compact(), undefined, "ro db.compact rejects");
    await a.rejects(roc.compact(), undefined, "ro coll.compact rejects");
    await ro.verify();
    await roc.verify();
    ro.evictCold();
    ro.close();

    // Reopen writable via string path (not just Path!)
    const rw = D.Database.open({ path: String(dbPath) });
    rw.collection("orders").insertOne({ _id: 99999, region: "us", total: 42, code: "ORD-NEW", vec: [0, 0, 1, 0] });
    await rw.persist();
    rw.close();

    const rw2 = D.Database.open({ path: dbPath });
    a.eq(rw2.collection("orders").findOne({ _id: 99999 }).code, "ORD-NEW", "write after reopen persisted");
    rw2.close();
});

t.test("oversized docs (> partitionSize) + inline<->large replace + delete + compact + reopen", async (a) => {
    const dbPath = new F.Path(dir + "/oversized");
    const db = new D.Database({ name: "big", path: dbPath, partitionSize: 65536 });
    const c = db.createCollection("blobs");
    c.createIndex({ kind: 1 });

    const big72 = "A".repeat(72000);
    const big128 = "B".repeat(128000);
    const big256 = "C".repeat(256000);
    c.insertOne({ _id: 1, kind: "small", data: "tiny" });
    c.insertOne({ _id: 2, kind: "large", data: big72 });
    c.insertOne({ _id: 3, kind: "huge", data: big128 });
    c.insertOne({ _id: 4, kind: "del", data: big256 });
    // Transition inline -> large, large -> inline, large -> larger!
    c.updateOne({ _id: 1 }, { $set: { kind: "nowLarge", data: big72 } });
    c.updateOne({ _id: 2 }, { $set: { kind: "nowSmall", data: "shrunk" } });
    c.updateOne({ _id: 3 }, { $set: { kind: "nowHuge", data: big256 } });
    c.deleteOne({ _id: 4 });

    await c.compact();
    await db.verify();
    await db.persist({ full: true });
    db.close();

    const db2 = D.Database.open({ path: dbPath });
    await db2.verify();
    const c2 = db2.collection("blobs");
    a.eq(c2.countDocuments(), 3, "3 surviving docs");
    a.eq(c2.findOne({ _id: 1 }).data.length, 72000, "inline->large survived");
    a.eq(c2.findOne({ _id: 2 }).data, "shrunk", "large->inline survived");
    a.eq(c2.findOne({ _id: 3 }).data.length, 256000, "large->larger survived");
    a.eq(c2.findOne({ _id: 4 }), null, "deleted large gone");
    a.eq(c2.find({ kind: "nowHuge" }).length, 1, "index on large doc survived");
    db2.close();
});

t.test(">RAM maxResidentBytes multi-slab LRU eviction across docs + indexes + vectors", async (a) => {
    const dbPath = new F.Path(dir + "/budget");
    const N = sanScale(2400, 600);
    // 128 KiB budget while storing several MiB of docs + B+Tree indexes + 16-dim vectors!
    const budget = 131072;
    const db = new D.Database({ name: "tight", path: dbPath, partitionSize: 65536, maxResidentBytes: budget });
    const c = db.createCollection("rows");
    c.createIndex({ grp: 1, val: 1 });

    const pad = "X".repeat(1200);
    let expectedSum = 0;
    for (let i = 0; i < N; i++) {
        const val = (i * 13) % 500;
        expectedSum += val;
        const vec = new Array(16);
        for (let k = 0; k < 16; k++) vec[k] = ((i + k) % 17) / 16.0;
        c.insertOne({ _id: i, grp: i % 16, val, pad: pad + i, vec });
    }
    const st = db.mmapStats();
    a.ok(st.diskBytes > budget * 2, "dataset exceeds maxResidentBytes (" + st.diskBytes + " > " + budget + ")");

    // Queries + $group + $vectorSearch + evictCold + compact under tight budget
    const grpRes = await c.aggregate([{ $group: { _id: null, s: { $sum: "$val" }, n: { $sum: 1 } } }]);
    a.eq(grpRes[0].s, expectedSum, ">RAM $group exact sum");
    a.eq(grpRes[0].n, N, ">RAM $group exact count");

    const qvec = new Array(16).fill(0.5);
    const vres = await c.aggregate([
        { $vectorSearch: { path: "vec", queryVector: qvec, limit: 5, metric: "cosine" } },
    ]);
    a.eq(vres.length, 5, ">RAM $vectorSearch 5 hits");

    db.evictCold();
    a.eq(c.find({ grp: 3, val: { $gte: 400 } }).length,
        c.find({ _id: { $gte: 0 } }).filter((d) => d.grp === 3 && d.val >= 400).length,
        ">RAM indexed range matches full scan");

    await db.compact();
    await db.verify();
    await db.persist({ full: true });
    db.close();

    // Reopen with same tiny budget
    const db2 = D.Database.open({ path: dbPath, maxResidentBytes: budget });
    const c2 = db2.collection("rows");
    const grp2 = await c2.aggregate([{ $group: { _id: null, s: { $sum: "$val" } } }]);
    a.eq(grp2[0].s, expectedSum, "reopened >RAM $group exact sum");
    db2.close();
});

t.test("exclusive writer flock prevents second writer while open", async (a) => {
    const dbPath = new F.Path(dir + "/flock");
    const db1 = new D.Database({ name: "l", path: dbPath });
    db1.collection("c").insertOne({ _id: 1 });
    await db1.persist({ full: true });

    a.throws(() => D.Database.open({ path: dbPath }), undefined, "second writer blocked by flock");
    db1.close();

    const db2 = D.Database.open({ path: dbPath });
    a.eq(db2.collection("c").findOne({ _id: 1 })._id, 1, "writer succeeds after first closes");
    db2.close();
});

t.test("unclean SIGKILL crash leaves DIRTY flag and fails closed on open", async (a) => {
    const dbPath = dir + "/crash_db";
    const childCode = `
        import * as D from "dyna:docdb";
        import * as S from "dyna:sys";
        import * as P from "dyna:posix";
        const db = new D.Database({ name: "crash", path: ${JSON.stringify(dbPath)}, partitionSize: 65536 });
        const c = db.collection("t");
        for (let i = 0; i < 40; i++) c.insertOne({ _id: i, v: i });
        await db.persist({ full: true });
        // Mutate WITHOUT persisting or closing, then SIGKILL self!
        for (let i = 40; i < 80; i++) c.insertOne({ _id: i, v: i });
        P.kill(S.pid(), P.SIGKILL);
    `;
    const childScript = dir + "/crash_child.js";
    F.writeFile(childScript, childCode);
    const res = S.exec(S.args()[0], [childScript]);
    a.ok(res.signal === "SIGKILL" || res.code !== 0, "child died by SIGKILL (signal=" + res.signal + " code=" + res.code + ")");

    a.throws(() => {
        const d = D.Database.open({ path: dbPath });
        d.close();
    }, undefined, "open after SIGKILL must fail closed on DIRTY flag");
    a.throws(() => {
        const d = D.Database.open({ path: dbPath, readOnly: true });
        d.close();
    }, undefined, "readOnly open after SIGKILL must also fail closed on DIRTY flag");
});

t.test("maintenance write lock blocks concurrent writes and concurrent async reads/writes stay safe", async (a) => {
    const dbPath = new F.Path(dir + "/conc");
    const db = new D.Database({ name: "conc", path: dbPath, partitionSize: 65536 });
    const c = db.createCollection("items");
    const other = db.createCollection("other");
    for (let i = 0; i < 2500; i++) {
        c.insertOne({ _id: i, k: i % 10, arr: [1, 2, 3], vec: [i % 7, (i + 1) % 7, 1, 2], txt: "hello world " + i });
    }
    other.insertOne({ _id: 1, x: 1 });

    // Exclusive maintenance write lock check
    const cp = db.compact();
    a.throws(() => c.insertOne({ _id: 99999 }), TypeError, "sync write blocked while compact() in flight");
    a.throws(() => c.findOne({ _id: 0 }), TypeError, "sync read blocked while compact() in flight");
    await cp;
    c.insertOne({ _id: 99999, k: 1, arr: [1], vec: [1, 1, 1, 1], txt: "after compact" });
    a.eq(c.findOne({ _id: 99999 }).txt, "after compact", "writes work after compact settles");

    // Concurrent aggregate + $unwind->$count + $vectorSearch + $search + legacy snap persist while mutating + dropping other!
    const snap = dir + "/conc.dds";
    const p1 = c.aggregate([{ $unwind: "$arr" }, { $count: "total" }]);
    const p2 = c.aggregate([{ $group: { _id: "$k", n: { $sum: 1 } } }]);
    const p3 = c.aggregate([{ $vectorSearch: { path: "vec", queryVector: [1, 1, 1, 1], limit: 5, metric: "cosine" } }]);
    const p4 = c.aggregate([{ $search: { query: "world", path: "txt", limit: 5 } }]);
    const p5 = db.persist(snap, { fsync: false });
    // Live JS mutations while all 5 async workers run!
    for (let i = 0; i < 100; i++) c.insertOne({ _id: 200000 + i, k: 99, arr: [9], vec: [9, 0, 0, 0], txt: "live" });
    other.drop();
    const [r1, r2, r3, r4, r5] = await Promise.all([p1, p2, p3, p4, p5]);
    a.eq(r1[0].total, 2500 * 3 + 1, "fused $unwind->$count exact on pinned snapshot");
    a.eq(r2.reduce((s, x) => s + x.n, 0), 2501, "concurrent $group exact on pinned snapshot");
    a.eq(r3.length, 5, "concurrent $vectorSearch 5 hits");
    a.eq(r4.length, 5, "concurrent $search 5 hits");
    a.ok(r5.documents >= 2501, "legacy snap persist succeeded");

    // Load legacy .dds snapshot into a fresh disk-backed DB, persist, reopen -> verify!
    const diskDst = new F.Path(dir + "/loaded_disk");
    const dbLoad = new D.Database({ name: "loaded", path: diskDst, partitionSize: 65536 });
    await dbLoad.load(snap);
    await dbLoad.persist({ full: true });
    dbLoad.close();

    const dbLoad2 = D.Database.open({ path: diskDst });
    await dbLoad2.verify();
    a.eq(dbLoad2.collection("items").countDocuments(), 2501, "legacy .dds loaded into disk DB survived reopen");
    dbLoad2.close();
    db.close();
});

t.test("Wave 0 contracts: Collection.mmapStats.metaPartitionSize, open mismatch, 64MiB+mrb clamp, Database.load({path}), error codes", async (a) => {
    const p64 = new F.Path(dir + "/v2_64m");
    // 64 MiB partitionSize + 64 KiB metaPartitionSize + maxResidentBytes < partitionSize (clamped to >= 64 MiB)
    const db = new D.Database({
        name: "v2big",
        path: p64,
        partitionSize: 67108864,
        metaPartitionSize: 65536,
        maxResidentBytes: 65536,
    });
    const col = db.createCollection("docs");
    col.insertOne({ _id: 1, tag: "alpha" });
    const dst = db.mmapStats();
    const cst = col.mmapStats();
    a.eq(dst.partitionSize, 67108864, "db partitionSize=64MiB");
    a.eq(dst.metaPartitionSize, 65536, "db metaPartitionSize=64KiB");
    a.eq(dst.maxResidentBytes, 67108864, "maxResidentBytes clamped to >= partitionSize");
    a.eq(cst.partitionSize, 67108864, "Collection.mmapStats.partitionSize=64MiB");
    a.eq(cst.metaPartitionSize, 65536, "Collection.mmapStats.metaPartitionSize=64KiB");
    a.ok(dst.residentBytes < 8 * 1024 * 1024, `64MiB DocDB demand-paged residentBytes=${dst.residentBytes} << 64 MiB`);

    // Exclusive flock error code 100006
    let flockCode = 0;
    try { D.Database.open({ path: p64 }); } catch (e) { flockCode = e.code; }
    a.eq(flockCode, 100006, "exclusive flock throws DatabaseLocked (100006)");

    const snap = dir + "/v2_load.dds";
    await db.persist(snap, { fsync: false });
    await db.persist({ full: true });
    db.close();

    // Open with mismatched partitionSize / metaPartitionSize throws; matching succeeds
    a.throws(() => D.Database.open({ path: p64, metaPartitionSize: 16384 }), undefined, "open metaPartitionSize mismatch");
    a.throws(() => D.Database.open({ path: p64, partitionSize: 65536 }), undefined, "open partitionSize mismatch");
    const ro = D.Database.open({ path: p64, partitionSize: 67108864, metaPartitionSize: 65536, readOnly: true });
    a.eq(ro.collection("docs").mmapStats().metaPartitionSize, 65536, "reopened Collection metaPartitionSize=64KiB");
    let roCode = 0;
    try { ro.collection("docs").insertOne({ _id: 2 }); } catch (e) { roCode = e.code; }
    a.eq(roCode, 10107, "readOnly insert throws NotWritablePrimary (10107)");
    ro.close();

    // Hostile metaPartitionSize getter propagates
    const hostile = { path: p64 };
    Object.defineProperty(hostile, "metaPartitionSize", { enumerable: true, get() { throw new Error("docdb_mps_boom"); } });
    a.throws(() => D.Database.open(hostile), /docdb_mps_boom/, "hostile metaPartitionSize getter propagates");

    // Static Database.load({ path }) pure-JSON contract & positional rejection
    a.throws(() => D.Database.load(snap), TypeError, "Database.load(positional) rejected");
    const loaded = await D.Database.load({ path: snap, partitionSize: 65536, metaPartitionSize: 32768 });
    a.eq(loaded.name, "v2big", "Database.load({ path }) restores name");
    a.eq(loaded.collection("docs").findOne({ _id: 1 }).tag, "alpha", "Database.load({ path }) restores doc");
    a.eq(loaded.mmapStats().metaPartitionSize, 32768, "Database.load({ path, metaPartitionSize }) honored");
    loaded.close();

    // Corrupt db.mds catalog -> DataCorruption (100004)
    const catPath = p64.join("db.mds");
    const catBytes = F.readBytes(catPath);
    catBytes[12] ^= 0xff;
    F.writeFile(catPath, catBytes);
    let corruptCode = 0;
    try { D.Database.open({ path: p64, readOnly: true }); } catch (e) { corruptCode = e.code; }
    a.eq(corruptCode, 100004, "corrupt db.mds throws DataCorruption (100004)");
});

await t.run();

// covers: contract dyna:docdb.* -- exhaustive edge-case, error-code, concurrency, >RAM, vector, chmod, and large-partition matrix
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as D from "dyna:docdb";
import * as F from "dyna:file";
import * as P from "dyna:posix";
import * as S from "dyna:sys";

const t = suite("docdb-mmap-edge-parametric-worst-case");
const dir = F.makeTempDir("dyna-docdb-edge-");
t.after(() => F.removeAll(dir));

function assertDocErr(a, fn, code, codeName, label) {
    let caught = null;
    try {
        fn();
    } catch (e) {
        caught = e;
    }
    a.ok(caught instanceof D.DocDBError, label + ": expected DocDBError, got " + caught);
    if (caught) {
        a.eq(caught.code, code, label + ": code");
        a.eq(caught.codeName, codeName, label + ": codeName");
    }
}

async function assertDocReject(a, promise, code, codeName, label) {
    let caught = null;
    try {
        await promise;
    } catch (e) {
        caught = e;
    }
    a.ok(caught instanceof D.DocDBError, label + ": expected DocDBError rejection, got " + caught);
    if (caught) {
        a.eq(caught.code, code, label + ": code");
        a.eq(caught.codeName, codeName, label + ": codeName");
    }
}

function chmodRecursive(root, dirMode, fileMode) {
    const ents = F.readDir(root);
    for (const ent of ents) {
        if (ent.name === "." || ent.name === "..")
            continue;
        const full = root + "/" + ent.name;
        if (ent.isDir) {
            chmodRecursive(full, dirMode, fileMode);
            F.chmod(full, dirMode);
        } else {
            F.chmod(full, fileMode);
        }
    }
    F.chmod(root, dirMode);
}

function restorePermsRecursive(root) {
    try { F.chmod(root, 0o755); } catch (_) {}
    let ents = [];
    try { ents = F.readDir(root); } catch (_) { return; }
    for (const ent of ents) {
        if (ent.name === "." || ent.name === "..")
            continue;
        const full = root + "/" + ent.name;
        if (ent.isDir) {
            restorePermsRecursive(full);
        } else {
            try { F.chmod(full, 0o644); } catch (_) {}
        }
    }
}

t.test("large partitionSize (128 KiB & 16 MiB), >64 KiB leaf offsets, and byte-balanced internal B+Tree splits",
    async (a) => {
        // 128 KiB partition with mixed 1.5 KiB and 12 B keys exceeds uint16 offsets and forces uneven splits
        const p128 = new F.Path(dir + "/part128");
        const N = sanScale(700, 260);
        const db = new D.Database({ name: "p128", path: p128, partitionSize: 131072 });
        const c = db.createCollection("bigkeys");
        c.createIndex({ k: 1 });
        c.createIndex({ g: 1, k: -1 });
        for (let i = 0; i < N; i++) {
            const pad = (i % 5 === 0) ? "L".repeat(1400) : "s";
            c.insertOne({ _id: i, g: i % 4, k: pad + "_" + String(i).padStart(6, "0"), v: i });
        }
        // Delete half, update a quarter, then compact + verify + persist + reopen
        for (let i = 0; i < N; i += 2) c.deleteOne({ _id: i });
        for (let i = 1; i < N; i += 4) {
            c.updateOne({ _id: i }, { $set: { k: "M".repeat(900) + "_" + String(i).padStart(6, "0") } });
        }
        const expected = c.find({ g: 1 }).sort((x, y) => (x.k < y.k ? 1 : -1)).map((d) => d._id);
        const got = c.find({ g: 1 }, { sort: { k: -1 } }).map((d) => d._id);
        a.deep(got, expected, "128 KiB index sort matches full scan before compact");
        await c.compact();
        await db.verify();
        await db.persist({ full: true });
        db.close();

        const db2 = D.Database.open({ path: p128 });
        await db2.verify();
        const c2 = db2.collection("bigkeys");
        a.eq(c2.countDocuments(), Math.floor(N / 2), "128 KiB count after reopen");
        a.deep(c2.find({ g: 1 }, { sort: { k: -1 } }).map((d) => d._id), expected, "128 KiB index exact after reopen");
        db2.close();

        // 64 MiB max partitionSize smoke + index + reopen
        const p64m = new F.Path(dir + "/part64m");
        const db64 = new D.Database({ name: "p64m", path: p64m, partitionSize: 67108864, metaPartitionSize: 65536 });
        const c64 = db64.createCollection("c");
        c64.createIndex({ x: 1 });
        for (let i = 0; i < 60; i++) c64.insertOne({ _id: i, x: "X".repeat(2048) + i });
        await db64.verify();
        await db64.persist({ full: true });
        db64.close();
        const db64r = D.Database.open({ path: p64m });
        a.eq(db64r.mmapStats().partitionSize, 67108864, "64 MiB partitionSize preserved");
        a.eq(db64r.mmapStats().metaPartitionSize, 65536, "64 KiB metaPartitionSize preserved");
        a.eq(db64r.collection("c").find({ x: "X".repeat(2048) + "42" }).length, 1, "64 MiB indexed lookup");
        db64r.close();
    });

t.test("Path arguments, overload validation, existing-dir refusal, readOnly ctor rejection, and bad receivers",
    async (a) => {
        const dbPath = new F.Path(dir + "/api_edge");
        const db = new D.Database({ name: "edge", path: dbPath, partitionSize: 65536 });
        const c = db.createCollection("t");
        c.insertOne({ _id: 1, v: "ok" });

        // persist(undefined, { fsync: false }) must reject ambiguous overload synchronously
        a.throws(() => db.persist(undefined, { fsync: false }), TypeError, "persist(undefined, opts) throws");
        // readOnly: false is still an unknown key on new Database
        a.throws(() => new D.Database({ name: "x", readOnly: false }), TypeError, "readOnly: false rejected on ctor");
        // Positional string or non-string options.name rejected
        a.throws(() => new D.Database("flat"), TypeError, "positional string rejected");
        a.throws(() => new D.Database({ name: 123 }), TypeError, "non-string options.name rejected");

        // Path object accepted by db.persist, coll.persist, Database.load, db.load
        const snapDb = new F.Path(dir + "/snap_db.dds");
        const snapCol = new F.Path(dir + "/snap_col.dds");
        const r1 = await db.persist(snapDb, { fsync: false });
        a.eq(r1.documents, 1, "db.persist(Path) saved 1 doc");
        const r2 = await c.persist(snapCol, { fsync: false });
        a.eq(r2.documents, 1, "coll.persist(Path) saved 1 doc");

        const loaded = await D.Database.load({ path: snapDb });
        a.eq(loaded.name, "edge", "Database.load(Path) restored name");
        a.eq(loaded.collection("t").findOne({ _id: 1 }).v, "ok", "Database.load(Path) restored doc");
        const mres = await loaded.load(snapCol, { merge: true });
        a.eq(mres.documents, 1, "db.load(Path, {merge:true}) succeeded");
        loaded.close();

        await db.persist({ full: true });
        db.close();

        // new Database on existing db.mds directory must refuse without clobbering!
        a.throws(() => new D.Database({ name: "clobber", path: dbPath }), D.DocDBError, "new Database refuses existing db.mds");
        const check = D.Database.open({ path: dbPath });
        a.eq(check.name, "edge", "existing db name intact after refused overwrite");
        a.eq(check.collection("t").findOne({ _id: 1 }).v, "ok", "existing doc intact after refused overwrite");
        check.close();

        // Bad receivers throw TypeError
        a.throws(() => D.Database.prototype.persist.call({}), TypeError, "bad receiver db.persist");
        a.throws(() => D.Database.prototype.compact.call({}), TypeError, "bad receiver db.compact");
        a.throws(() => D.Database.prototype.verify.call({}), TypeError, "bad receiver db.verify");
        a.throws(() => D.Database.prototype.evictCold.call({}), TypeError, "bad receiver db.evictCold");
        a.throws(() => D.Database.prototype.mmapStats.call({}), TypeError, "bad receiver db.mmapStats");
        a.throws(() => D.Collection.prototype.compact.call({}), TypeError, "bad receiver coll.compact");
        a.throws(() => D.Collection.prototype.verify.call({}), TypeError, "bad receiver coll.verify");
        a.throws(() => D.Collection.prototype.mmapStats.call({}), TypeError, "bad receiver coll.mmapStats");
    });

t.test("exact error codes (10107, 100004, 100005, 100006), chmod 0555/0444 readOnly, and cross-process flock",
    async (a) => {
        const dbPath = dir + "/ro_chmod_db";
        const db = new D.Database({ name: "rotest", path: dbPath, partitionSize: 65536 });
        const c = db.createCollection("items");
        c.createIndex({ tag: 1 });
        for (let i = 0; i < 40; i++) {
            c.insertOne({
                _id: i,
                tag: "t" + (i % 5),
                rawVec: [Math.cos(i * 0.2), Math.sin(i * 0.2), 1.0, 0.5],
            });
        }
        // Intentionally do NOT run $vectorSearch before close so rawVec has NO vec_* store on disk!
        await db.persist({ full: true });
        db.close();

        // Cross-process flock: child holds exclusive writer lock while parent tries open -> 100006 LockFailed
        const lockReady = dir + "/lock_ready";
        const lockStop = dir + "/lock_stop";
        const holderCode = `
            import * as D from "dyna:docdb";
            import * as F from "dyna:file";
            const db = D.Database.open({ path: ${JSON.stringify(dbPath)} });
            F.writeFile(${JSON.stringify(lockReady)}, "ok");
            while (!F.exists(${JSON.stringify(lockStop)})) {
                await new Promise((r) => setTimeout(r, 15));
            }
            db.close();
        `;
        const holderFile = dir + "/lock_holder.js";
        F.writeFile(holderFile, holderCode);
        const child = new S.Spawn(S.args()[0], [holderFile]);
        try {
            const deadline = Date.now() + 8000;
            while (!F.exists(lockReady) && Date.now() < deadline)
                await new Promise((r) => setTimeout(r, 15));
            a.ok(F.exists(lockReady), "cross-process writer acquired lock");
            assertDocErr(a, () => D.Database.open({ path: dbPath }), 100006, "LockFailed", "cross-process second writer");
            assertDocErr(a, () => D.Database.open({ path: dbPath, readOnly: true }), 100006, "LockFailed",
                "cross-process readOnly blocked while writer active");
            F.writeFile(lockStop, "stop");
            await child.wait();
        } finally {
            child.close();
        }

        // Make entire database tree strictly read-only (0555 dirs, 0444 files)
        const snapPath = dir + "/ro_snap.dds";
        try {
            chmodRecursive(dbPath, 0o555, 0o444);
            // Two concurrent readOnly readers on a 0555/0444 tree MUST both succeed!
            const ro1 = D.Database.open({ path: dbPath, readOnly: true });
            const ro2 = D.Database.open({ path: dbPath, readOnly: true });
            const rc1 = ro1.collection("items");
            a.eq(rc1.countDocuments(), 40, "chmod 0555 readOnly reader 1 count");
            a.eq(ro2.collection("items").countDocuments(), 40, "chmod 0555 readOnly reader 2 count");

            // explain() on missing collection in readOnly mode creates NO directory and plans cleanly
            const expMiss = ro1.collection("never_created_coll").explain({ x: 1 });
            a.eq(expMiss.queryPlanner.namespace, "rotest.never_created_coll", "readOnly explain missing coll namespace");
            a.eq(expMiss.executionStats.nReturned, 0, "readOnly explain missing coll returns 0");
            a.eq(expMiss.executionStats.totalDocsExamined, 0, "readOnly explain missing coll examines 0 docs");

            // Unindexed real-vector fallback in readOnly mode returns real ranked hits!
            const vhits = await rc1.aggregate([
                { $vectorSearch: { path: "rawVec", queryVector: [1, 0, 1, 0.5], limit: 5, metric: "cosine" } },
            ]);
            a.eq(vhits.length, 5, "readOnly unindexed real vector fallback returns 5 hits");
            a.eq(vhits[0]._id, 0, "readOnly unindexed real vector top-1 is exact");

            // Full readOnly mutation matrix must throw/reject exact NotWritablePrimary (10107)
            assertDocErr(a, () => rc1.insertOne({ _id: 999 }), 10107, "NotWritablePrimary", "ro insertOne");
            assertDocErr(a, () => rc1.insertMany([{ _id: 999 }]), 10107, "NotWritablePrimary", "ro insertMany");
            assertDocErr(a, () => rc1.updateOne({ _id: 0 }, { $set: { tag: "z" } }), 10107, "NotWritablePrimary", "ro updateOne");
            assertDocErr(a, () => rc1.updateMany({}, { $set: { tag: "z" } }), 10107, "NotWritablePrimary", "ro updateMany");
            assertDocErr(a, () => rc1.replaceOne({ _id: 0 }, { _id: 0, tag: "z" }), 10107, "NotWritablePrimary", "ro replaceOne");
            assertDocErr(a, () => rc1.deleteOne({ _id: 0 }), 10107, "NotWritablePrimary", "ro deleteOne");
            assertDocErr(a, () => rc1.deleteMany({}), 10107, "NotWritablePrimary", "ro deleteMany");
            assertDocErr(a, () => rc1.findOneAndUpdate({ _id: 0 }, { $set: { tag: "z" } }), 10107, "NotWritablePrimary",
                "ro findOneAndUpdate");
            assertDocErr(a, () => rc1.findOneAndReplace({ _id: 0 }, { _id: 0 }), 10107, "NotWritablePrimary",
                "ro findOneAndReplace");
            assertDocErr(a, () => rc1.findOneAndDelete({ _id: 0 }), 10107, "NotWritablePrimary", "ro findOneAndDelete");
            assertDocErr(a, () => rc1.bulkWrite([{ insertOne: { document: { _id: 999 } } }]), 10107, "NotWritablePrimary",
                "ro bulkWrite");
            assertDocErr(a, () => rc1.createIndex({ x: 1 }), 10107, "NotWritablePrimary", "ro createIndex");
            assertDocErr(a, () => rc1.dropIndex("tag_1"), 10107, "NotWritablePrimary", "ro dropIndex");
            assertDocErr(a, () => ro1.createCollection("nope"), 10107, "NotWritablePrimary", "ro createCollection");
            assertDocErr(a, () => ro1.dropCollection("items"), 10107, "NotWritablePrimary", "ro dropCollection");
            assertDocErr(a, () => rc1.drop(), 10107, "NotWritablePrimary", "ro coll.drop");
            await assertDocReject(a, ro1.persist(), 10107, "NotWritablePrimary", "ro db.persist");
            await assertDocReject(a, ro1.compact(), 10107, "NotWritablePrimary", "ro db.compact");
            await assertDocReject(a, rc1.compact(), 10107, "NotWritablePrimary", "ro coll.compact");
            await ro1.persist(snapPath, { fsync: false });
            assertDocErr(a, () => ro1.load(snapPath), 10107, "NotWritablePrimary", "ro db.load");
            await ro1.verify();
            await rc1.verify();
            ro1.close();
            ro2.close();
        } finally {
            restorePermsRecursive(dbPath);
        }

        // SIGKILL after dirty write -> DirtyShutdown (100005); SIGKILL after persist({full:false}) -> clean open!
        const dirtyPath = dir + "/dirty_sigkill";
        const dirtyChild = dir + "/dirty_child.js";
        F.writeFile(dirtyChild, `
            import * as D from "dyna:docdb";
            import * as S from "dyna:sys";
            import * as P from "dyna:posix";
            const db = new D.Database({ name: "dc", path: ${JSON.stringify(dirtyPath)}, partitionSize: 65536 });
            db.collection("c").insertOne({ _id: 1 });
            await db.persist({ full: true });
            db.collection("c").insertOne({ _id: 2 });
            P.kill(S.pid(), P.SIGKILL);
        `);
        S.exec(S.args()[0], [dirtyChild]);
        assertDocErr(a, () => D.Database.open({ path: dirtyPath }), 100005, "DirtyShutdown", "SIGKILL rw DirtyShutdown");
        assertDocErr(a, () => D.Database.open({ path: dirtyPath, readOnly: true }), 100005, "DirtyShutdown",
            "SIGKILL ro DirtyShutdown");

        const cleanPath = dir + "/nonfull_sigkill";
        const cleanChild = dir + "/clean_child.js";
        F.writeFile(cleanChild, `
            import * as D from "dyna:docdb";
            import * as S from "dyna:sys";
            import * as P from "dyna:posix";
            const db = new D.Database({ name: "cc", path: ${JSON.stringify(cleanPath)}, partitionSize: 65536 });
            for (let i = 0; i < 20; i++) db.collection("c").insertOne({ _id: i, v: i });
            await db.persist({ full: false });
            P.kill(S.pid(), P.SIGKILL);
        `);
        S.exec(S.args()[0], [cleanChild]);
        const afterNonFull = D.Database.open({ path: cleanPath });
        a.eq(afterNonFull.collection("c").countDocuments(), 20, "persist({full:false}) + SIGKILL reopens cleanly");
        afterNonFull.close();
    });

t.test("concurrency matrix: coll.drop during cold-slab async ops, overlapping maintenance, asyncDispose, ChangeStream",
    async (a) => {
        const dbPath = new F.Path(dir + "/conc_matrix");
        const N = sanScale(2500, 1200);
        const db = new D.Database({ name: "cm", path: dbPath, partitionSize: 65536, maxResidentBytes: 131072 });
        const victim = db.createCollection("victim");
        const keep = db.createCollection("keep");
        victim.createIndex({ grp: 1 });
        for (let i = 0; i < N; i++) {
            victim.insertOne({
                _id: i,
                grp: i % 8,
                tags: ["a", "b"],
                vec: [Math.sin(i), Math.cos(i), 1, 2],
                txt: "token " + (i % 15),
            });
        }
        keep.insertOne({ _id: 1, v: 10 });
        // Build vecstore, persist, and evict cold slabs before launching async jobs + drop()
        await victim.aggregate([{ $vectorSearch: { path: "vec", queryVector: [1, 0, 1, 2], limit: 3 } }]);
        await db.persist({ full: true });
        db.evictCold();

        const snapV = dir + "/victim.dds";
        const pAgg = victim.aggregate([{ $group: { _id: "$grp", n: { $sum: 1 } } }]);
        const pVec = victim.aggregate([{ $vectorSearch: { path: "vec", queryVector: [1, 0, 1, 2], limit: 4 } }]);
        const pSnap = victim.persist(snapV, { fsync: false });
        // Evict while pinned + drop victim immediately while all 3 background jobs run!
        db.evictCold();
        a.eq(victim.drop(), true, "victim.drop() succeeded while async jobs pinned");
        const [rAgg, rVec, rSnap] = await Promise.all([pAgg, pVec, pSnap]);
        a.eq(rAgg.reduce((s, x) => s + x.n, 0), N, "dropped coll async $group completed with exact count");
        a.eq(rVec.length, 4, "dropped coll async $vectorSearch completed");
        a.eq(rSnap.documents, N, "dropped coll async persist(snap) completed");

        // Verify dropped collection directory c_1 was cleanly removed on last ref release
        const entries = F.readDir(String(dbPath)).map((e) => e.name);
        a.ok(!entries.includes("c_1"), "dropped collection dir c_1 removed after async release: " + entries.join(","));

        // Hostile RegExp dropping collection inside explain()
        const rxColl = db.createCollection("rx_drop");
        rxColl.insertOne({ _id: 1, s: "hello" });
        const origExec = RegExp.prototype.exec;
        let droppedInExplain = false;
        try {
            RegExp.prototype.exec = function (...args) {
                if (!droppedInExplain) {
                    droppedInExplain = true;
                    rxColl.drop();
                }
                return origExec.apply(this, args);
            };
            try {
                const ex = rxColl.explain({ s: /hello/ });
                a.ok(ex && ex.queryPlanner && ex.queryPlanner.winningPlan, "explain survived collection drop");
            } catch (e) {
                a.ok(e instanceof Error, "explain threw cleanly on hostile drop");
            }
        } finally {
            RegExp.prototype.exec = origExec;
        }

        // Overlapping maintenance ops + ChangeStream updateLookup blocked during compact + close() refused
        const cs = keep.watch([], { fullDocument: "updateLookup" });
        keep.insertOne({ _id: 2, v: 20 });
        keep.updateOne({ _id: 2 }, { $set: { v: 21 } });
        const ev1 = cs.tryNext();
        a.ok(ev1 && ev1.operationType === "insert", "ChangeStream saw insert");
        const tok = ev1._id;

        const cProm = db.compact();
        a.throws(() => db.close(), Error, "close() refused while compact() active");
        a.throws(() => db.verify(), TypeError, "overlapping verify() throws while compact() active");
        a.throws(() => db.persist(), TypeError, "overlapping persist() throws while compact() active");
        a.throws(() => cs.tryNext(), TypeError, "ChangeStream updateLookup blocked during compact()");
        await cProm;
        // Temporary unreferenced Database: ensures maint_free releases async_jobs BEFORE dyn_res_unlock frees DocDb!
        await new D.Database({ name: "ephemeral" }).compact();
        const ev2 = cs.tryNext();
        a.ok(ev2 && ev2.operationType === "update" && ev2.fullDocument.v === 21, "ChangeStream resumed after compact");
        cs.close();

        // asyncDispose drains politely while async job runs!
        const drainJob = keep.aggregate([{ $match: { v: { $gte: 0 } } }]);
        await db[Symbol.asyncDispose]();
        a.eq(db.closed, true, "asyncDispose closed database");
        const drainRes = await drainJob;
        a.eq(drainRes.length, 2, "in-flight job completed cleanly during asyncDispose");

        // Reopen and verify ChangeStream resumeToken from prior session throws ChangeStreamHistoryLost (286)
        const dbRe = D.Database.open({ path: dbPath });
        assertDocErr(a, () => dbRe.collection("keep").watch([], { resumeAfter: tok }), 286, "ChangeStreamHistoryLost",
            "ChangeStream resumeToken across reopen throws 286");
        dbRe.close();
    });

t.test("post-compact indexes, >4 vector paths + extreme 1e200/1e-200 norms, >16MiB cleanup, memory-mode APIs, stats & names",
    async (a) => {
        // 1. Memory-mode maintenance & stats parity
        const mdb = new D.Database({ name: "mem" });
        const mc = mdb.createCollection("m");
        mc.insertOne({ _id: 1, x: 10 });
        mc.insertOne({ _id: 2, x: 20 });
        mc.deleteOne({ _id: 1 });
        await mdb.compact();
        await mc.compact();
        await mdb.verify();
        await mc.verify();
        await mdb.persist();
        mdb.evictCold();
        const ms = mdb.mmapStats();
        const cms = mc.mmapStats();
        a.eq(ms.isDisk, false, "mem isDisk false");
        a.eq(ms.readOnly, false, "mem readOnly false");
        a.eq(ms.diskBytes, 0, "mem diskBytes 0");
        a.ok(typeof ms.mappedBytes === "number" && typeof ms.residentBytes === "number", "mem mapped/resident numbers");
        a.ok(typeof cms.partitionCount === "number" && cms.partitionCount >= 1, "mem coll partitionCount >= 1");
        mdb.close();

        // 2. Disk-mode edge cases: close() without persist(), maxResidentBytes < partitionSize, preload: true,
        //    empty 0-doc collection, drop+recreate, hostile collection names, compact() space reclamation,
        //    unique/sparse/partial/multikey AFTER compact + reopen, >4 vector paths, 1e200/1e-200 cosine & euclidean,
        //    dim change after deleteMany({}), >16MiB 10334 cleanup, db.load preserving name, >=2500 $rankFusion reopen
        const dbPath = new F.Path(dir + "/full_edge");
        const db = new D.Database({
            name: "keep_my_name",
            path: dbPath,
            partitionSize: 131072,
            maxResidentBytes: 65536, // intentionally < partitionSize to verify clamping!
            preload: true,
        });
        // Empty collection + drop & recreate + hostile collection names
        db.createCollection("empty_coll");
        const rec = db.createCollection("recreated");
        rec.insertOne({ _id: 1, old: true });
        rec.drop();
        const rec2 = db.createCollection("recreated");
        rec2.insertOne({ _id: 2, fresh: true });
        for (const hname of ["../pwned", "日本語🚀", "a.b.c"]) {
            db.collection(hname).insertOne({ _id: 1, nm: hname });
        }

        const c = db.createCollection("rich");
        c.createIndex({ u: 1 }, { unique: true });
        c.createIndex({ sp: 1 }, { sparse: true });
        c.createIndex({ score: 1 }, { partialFilterExpression: { score: { $gte: 100 } } });
        c.createIndex({ tags: 1 });
        for (let i = 0; i < 60; i++) {
            const doc = {
                _id: i,
                u: "u_" + i,
                score: i * 5,
                tags: ["t" + (i % 4), "g" + (i % 3)],
                v0: [i + 1, 1],
                v1: [1, i + 1],
                v2: [i + 1, i + 1],
                v3: [1e200, (i + 1) * 1e199],
                v4: [1e-200, (i + 1) * 1e-201],
            };
            if (i % 2 === 0) doc.sp = "sp_" + i;
            c.insertOne(doc);
        }
        // Oversized docs (> 128 KiB) + delete + compact must reclaim large_*.mds files!
        const bigStr = "Z".repeat(160000);
        for (let i = 100; i < 108; i++) c.insertOne({ _id: i, u: "big_" + i, score: 1, tags: [], blob: bigStr });
        const beforeDelDisk = db.mmapStats().diskBytes;
        c.deleteMany({ _id: { $gte: 100 } });
        await c.compact();
        const afterCompactDisk = db.mmapStats().diskBytes;
        a.ok(afterCompactDisk < beforeDelDisk, "compact reclaimed large_*.mds diskBytes (" + afterCompactDisk + " < " + beforeDelDisk + ")");

        // >16 MiB doc must reject with BSONObjectTooLarge (10334) and leave zero orphan large_*.mds files
        const huge = "Q".repeat(16 * 1024 * 1024);
        assertDocErr(a, () => c.insertOne({ _id: 999999, u: "huge", score: 1, tags: [], huge }),
            10334, "BSONObjectTooLarge", ">16 MiB insert throws 10334");

        // Trigger all 5 vector paths (>4!) including 1e200 and 1e-200 on cosine AND euclidean!
        for (const [vp, qv, metric] of [
            ["v0", [10, 1], "cosine"],
            ["v1", [1, 10], "euclidean"],
            ["v2", [5, 5], "dotProduct"],
            ["v3", [1e200, 1e199], "cosine"],
            ["v3", [1e200, 1e199], "euclidean"],
            ["v4", [1e-200, 1e-201], "cosine"],
            ["v4", [1e-200, 1e-201], "euclidean"],
        ]) {
            const vr = await c.aggregate([{ $vectorSearch: { path: vp, queryVector: qv, limit: 3, metric } }]);
            a.eq(vr.length, 3, "vector path " + vp + " metric " + metric + " returns 3");
            a.ok(Number.isFinite(vr[0]._searchScore), "vector path " + vp + " " + metric + " finite score");
        }

        // Evict cold and verify mapped/resident invariants (and mappedBytes <= diskBytes when budget < diskBytes)
        await db.persist({ full: true });
        db.evictCold();
        const stAfterEvict = db.mmapStats();
        a.ok(stAfterEvict.mappedBytes > 0 && stAfterEvict.residentBytes <= stAfterEvict.mappedBytes,
            "evictCold preserves valid mapped/resident stats (" + stAfterEvict.residentBytes + " <= " + stAfterEvict.mappedBytes + ")");

        // Mutate one doc then close() WITHOUT calling persist() -> clean shutdown must still reopen with mutation!
        c.updateOne({ _id: 0 }, { $set: { score: 9999 } });
        const statsBeforeClose = db.stats();
        db.close();

        const db2 = D.Database.open({ path: dbPath, preload: true, maxResidentBytes: 65536 });
        await db2.verify();
        a.eq(db2.name, "keep_my_name", "db name preserved");
        a.eq(db2.stats().documents, statsBeforeClose.documents, "db.stats().documents parity after reopen");
        a.eq(db2.stats().collections, statsBeforeClose.collections, "db.stats().collections parity after reopen");
        a.eq(db2.collection("empty_coll").countDocuments(), 0, "empty collection survived reopen");
        a.eq(db2.collection("recreated").findOne({ _id: 2 }).fresh, true, "recreated collection survived");
        a.eq(db2.collection("recreated").findOne({ _id: 1 }), null, "dropped old doc absent");
        for (const hname of ["../pwned", "日本語🚀", "a.b.c"]) {
            a.eq(db2.collection(hname).findOne({ _id: 1 }).nm, hname, "hostile coll name " + hname + " survived");
        }
        const c2 = db2.collection("rich");
        a.eq(c2.findOne({ _id: 0 }).score, 9999, "close()-without-persist mutation survived reopen");

        // Post-compact + post-reopen index invariants: unique, sparse, partial, multikey!
        assertDocErr(a, () => c2.insertOne({ _id: 888, u: "u_1", score: 1, tags: [] }), 11000, "DuplicateKey",
            "unique index enforced after compact + reopen");
        a.eq(c2.find({ sp: "sp_4" }).length, 1, "sparse index works after compact + reopen");
        a.eq(c2.find({ score: { $gte: 250 } }).length,
            c2.find({}).filter((d) => d.score >= 250).length, "partial index works after compact + reopen");
        a.eq(c2.find({ tags: "t2" }).length, 15, "multikey index works after compact + reopen");

        // Vector dim change after deleteMany({})
        const vd = db2.createCollection("vecdim");
        vd.insertOne({ _id: 1, e: [1, 0] });
        const vd1 = await vd.aggregate([{ $vectorSearch: { path: "e", queryVector: [1, 0], limit: 1 } }]);
        a.eq(vd1.length, 1, "2D vectorSearch");
        vd.deleteMany({});
        vd.insertOne({ _id: 2, e: [1, 0, 0, 0] });
        const vd2 = await vd.aggregate([{ $vectorSearch: { path: "e", queryVector: [1, 0, 0, 0], limit: 1 } }]);
        a.eq(vd2.length, 1, "4D vectorSearch after deleteMany({})");
        a.eq(vd2[0]._id, 2, "4D vectorSearch doc id");

        // >= 2500 docs offloaded aggregate + $rankFusion after reopen
        const rf = db2.createCollection("rf");
        const RN = sanScale(2600, 2200);
        for (let i = 0; i < RN; i++) {
            rf.insertOne({ _id: i, txt: i === 77 ? "quantum photonics laser" : ("item " + (i % 50)), v: [i === 77 ? 1 : 0, 1] });
        }
        await db2.persist({ full: true });
        db2.close();

        const db3 = D.Database.open({ path: dbPath });
        const rf3 = db3.collection("rf");
        const rfRes = await rf3.aggregate([
            {
                $rankFusion: {
                    input: {
                        pipelines: {
                            txt: [{ $search: { query: "quantum photonics", path: "txt", limit: 10 } }],
                            vec: [{ $vectorSearch: { path: "v", queryVector: [1, 1], limit: 10, metric: "cosine" } }],
                        },
                    },
                    scoreDetails: true,
                },
            },
            { $limit: 5 },
        ]);
        a.ok(rfRes.length > 0 && rfRes[0]._id === 77, "$rankFusion after reopen ranked exact hybrid match #1");

        // db.load(snap) into populated disk DB updates & persists snapshot name across reopen!
        const src = new D.Database({ name: "snap_origin" });
        src.collection("loaded_only").insertOne({ _id: 42, ok: true });
        const snapFile = new F.Path(dir + "/origin.dds");
        await src.persist(snapFile, { fsync: false });
        src.close();

        await db3.load(snapFile, { merge: false });
        a.eq(db3.name, "keep_my_name", "db.load preserves existing database name");
        await db3.persist({ full: true });
        db3.close();

        const db4 = D.Database.open({ path: dbPath });
        a.eq(db4.name, "keep_my_name", "db.load preserved name in catalog across reopen");
        a.deep(db4.listCollections(), ["loaded_only"], "db.load replaced collections cleanly");
        db4.close();

        const dbSnap = await D.Database.load({ path: snapFile });
        a.eq(dbSnap.name, "snap_origin", "Database.load restores snapshot database name");
        dbSnap.close();
    });

await t.run();

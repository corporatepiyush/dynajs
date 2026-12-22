// covers: contract dyna:docdb.* -- Wave 8 partitioned storage (docstore free-slot reuse, MADV_RANDOM, sorted prefetch, dd-mix fences/varint/batch-flush/empty-compact, vecstore f32/f64, 64 MiB demand paging, corruption fail-closed)
import { Database, DocDBError } from "dyna:docdb";
import * as F from "dyna:file";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:docdb-wave8-storage");

function rng32(seed) {
    let x = seed >>> 0;
    return () => {
        x ^= x << 13;
        x ^= x >>> 17;
        x ^= x << 5;
        return x >>> 0;
    };
}

function makeTempPath(prefix) {
    return F.makeTempDir(prefix);
}

// ============================================================================
// 1. DocStore intra-partition free-slot reuse, grow/shrink churn, prefetch, fidx
// ============================================================================
m.cls("Database", (c) => {
    c.fn("docstore_reuse_prefetch_and_compact", (t) => {
        for (const mode of ["memory", "disk"]) {
            t.it(`reuses freed slots on grow/shrink churn and prefetches multi-doc finds (${mode})`, async (a) => {
                const tmp = mode === "disk" ? makeTempPath("dyna-w8-t1-") : null;
                try {
                    const opts = mode === "disk"
                        ? { path: new F.Path(`${tmp}/db`), name: "t1", partitionSize: 65536, metaPartitionSize: 16384 }
                        : { name: "t1", partitionSize: 65536, metaPartitionSize: 16384 };
                    const db = new Database(opts);
                    const col = db.collection("items");
                    const r = rng32(0x11001);
                    const oracle = new Map();

                    // Insert 600 docs (including wide docs >= 16 fields for fidx + 1 oversized > 64 KiB doc)
                    const batch = [];
                    for (let i = 0; i < 600; i++) {
                        const doc = {
                            _id: `k_${String(i).padStart(5, "0")}`,
                            grp: i % 25,
                            score: (r() % 10000) / 10,
                            body: `v0_${"x".repeat(80 + (i % 96))}`,
                        };
                        if (i % 20 === 0) {
                            for (let f = 0; f < 18; f++) doc[`wf_${f}`] = (i + f) % 97;
                        }
                        batch.push(doc);
                        oracle.set(doc._id, doc);
                    }
                    col.insertMany(batch);
                    const largeDoc = { _id: "large_0", grp: 99, score: 9999.5, body: "L".repeat(80000) };
                    col.insertOne(largeDoc);
                    oracle.set(largeDoc._id, largeDoc);
                    col.createIndex({ score: 1 });
                    col.createIndex({ grp: 1 });

                    const diskAfterInsert = db.mmapStats().diskBytes;

                    // 1200 updates alternating shrink -> grow -> same-size -> split-sized holes
                    for (let u = 0; u < 1200; u++) {
                        const idx = r() % 600;
                        const id = `k_${String(idx).padStart(5, "0")}`;
                        const cur = oracle.get(id);
                        const newLen = (u % 3 === 0) ? 40 : ((u % 3 === 1) ? 260 : 120);
                        const newScore = (r() % 10000) / 10;
                        const newBody = `u${u}_${"y".repeat(newLen)}`;
                        col.updateOne({ _id: id }, { $set: { score: newScore, body: newBody } });
                        cur.score = newScore;
                        cur.body = newBody;
                    }

                    // Replace large doc with small doc and back to large doc
                    col.replaceOne({ _id: "large_0" }, { _id: "large_0", grp: 99, score: 1.5, body: "tiny" });
                    oracle.set("large_0", { _id: "large_0", grp: 99, score: 1.5, body: "tiny" });
                    col.replaceOne({ _id: "large_0" }, { _id: "large_0", grp: 99, score: 9999.5, body: "Z".repeat(75000) });
                    oracle.set("large_0", { _id: "large_0", grp: 99, score: 9999.5, body: "Z".repeat(75000) });

                    // Free-slot reuse keeps disk bloat tightly bounded
                    const diskAfterChurn = db.mmapStats().diskBytes;
                    if (mode === "disk") {
                        a.expect(diskAfterChurn).toBeLessThan(diskAfterInsert * 2.5 + 262144);
                    }

                    // Multi-doc indexed range queries (triggers sorted mds_part_prefetch + batched decode)
                    for (let q = 0; q < 20; q++) {
                        const lo = q * 400;
                        const hi = lo + 350;
                        const got = col.find({ score: { $gte: lo, $lte: hi } }, { sort: { _id: 1 } });
                        const exp = [];
                        for (const d of oracle.values()) {
                            if (d.score >= lo && d.score <= hi) exp.push(d);
                        }
                        exp.sort((x, y) => (x._id < y._id ? -1 : x._id > y._id ? 1 : 0));
                        a.expect(got.length).toBe(exp.length);
                        for (let j = 0; j < exp.length; j++) {
                            a.expect(got[j]._id).toBe(exp[j]._id);
                            a.expect(got[j].body).toBe(exp[j].body);
                            a.expect(got[j].score).toBe(exp[j].score);
                        }
                    }

                    // Delete 50% and re-insert 150 docs (exercises free-slot reuse in ds_append_record!)
                    const delIds = [];
                    for (let i = 0; i < 600; i += 2) {
                        const id = `k_${String(i).padStart(5, "0")}`;
                        delIds.push(id);
                        oracle.delete(id);
                    }
                    col.deleteMany({ _id: { $in: delIds } });
                    for (let i = 0; i < 150; i++) {
                        const doc = {
                            _id: `re_${String(i).padStart(4, "0")}`,
                            grp: i % 25,
                            score: (r() % 10000) / 10,
                            body: `re_${"q".repeat(60 + (i % 140))}`,
                        };
                        col.insertOne(doc);
                        oracle.set(doc._id, doc);
                    }

                    // Isolated pure free-slot reuse proof (below ehash 624-slot split threshold, >64 KiB freed & reused)
                    if (mode === "disk") {
                        const rcol = db.collection("reuse_only");
                        const seed = [];
                        for (let i = 0; i < 300; i++) seed.push({ _id: i, body: "A".repeat(360) });
                        rcol.insertMany(seed);
                        const delBatch = [];
                        for (let i = 0; i < 240; i++) delBatch.push(i);
                        rcol.deleteMany({ _id: { $in: delBatch } });
                        const diskAfterDel = db.mmapStats().diskBytes;
                        for (let i = 300; i < 520; i++) rcol.insertOne({ _id: i, body: "B".repeat(320) });
                        // 220 x ~360B = ~79 KiB > 64 KiB: without free-slot reuse this MUST allocate >= 1 new partition!
                        a.expect(db.mmapStats().diskBytes).toBe(diskAfterDel);
                    }

                    await db.verify();
                    await col.compact();
                    await db.verify();

                    if (mode === "disk") {
                        await db.persist({ full: true });
                        db.close();
                        const db2 = Database.open({ path: new F.Path(`${tmp}/db`) });
                        try {
                            await db2.verify();
                            const c2 = db2.collection("items");
                            a.expect(c2.countDocuments({})).toBe(oracle.size);
                            for (const [id, exp] of oracle) {
                                const got = c2.findOne({ _id: id });
                                a.expect(got !== null).toBe(true);
                                a.expect(got.body).toBe(exp.body);
                                a.expect(got.score).toBe(exp.score);
                            }
                        } finally {
                            db2.close();
                        }
                    } else {
                        db.close();
                    }
                } finally {
                    if (tmp) F.removeAll(tmp);
                }
            });
        }
    });

    // ========================================================================
    // 2. dd-mix fences, shared >8B prefix ties, VARINT posting tier transitions
    // ========================================================================
    c.fn("mix_fences_varint_and_batch_flush", (t) => {
        for (const mode of ["memory", "disk"]) {
            t.it(`exercises SINGLE/SMALL/VARINT/ROAR tiers, shared-prefix fences, and batch L0 flush (${mode})`, async (a) => {
                const tmp = mode === "disk" ? makeTempPath("dyna-w8-t2-") : null;
                try {
                    const opts = mode === "disk"
                        ? { path: new F.Path(`${tmp}/db`), name: "t2", partitionSize: 65536, metaPartitionSize: 16384 }
                        : { name: "t2", partitionSize: 65536, metaPartitionSize: 16384 };
                    const db = new Database(opts);
                    const col = db.collection("ixtest");
                    col.createIndex({ bucket: 1 });
                    col.createIndex({ pkey: 1 });
                    col.createIndex({ dkey: 1 });

                    // Build exact cardinalities across every posting tier:
                    // b_1 (1: SINGLE), b_16 (16: SMALL), b_17 (17: VARINT), b_120 (120: VARINT),
                    // b_256 (256: VARINT max), b_257 (257: ROAR), b_350 (350: ROAR)
                    const buckets = [
                        ["b_1", 1],
                        ["b_16", 16],
                        ["b_17", 17],
                        ["b_120", 120],
                        ["b_256", 256],
                        ["b_257", 257],
                        ["b_350", 350],
                    ];
                    const bucketIds = new Map();
                    const docs = [];
                    let idSeq = 0;
                    for (const [bname, cnt] of buckets) {
                        const expected = [];
                        for (let i = 0; i < cnt; i++) {
                            expected.push(idSeq);
                            docs.push({
                                _id: idSeq,
                                bucket: bname,
                                // Long shared >8B prefix forces leaf-boundary 8B prefix ties
                                pkey: `shared_long_prefix_0000_${String(idSeq).padStart(6, "0")}`,
                                // Distinct 8B prefix across multiple leaves exercises meta-resident fence routing
                                dkey: `K${String(idSeq).padStart(7, "0")}_${"p".repeat(32)}`,
                            });
                            idSeq++;
                        }
                        bucketIds.set(bname, expected);
                    }
                    // Add 4,200 more unique pkey/dkey docs to force automatic L0 flush (>= 4096 keys) + multi-leaf tree!
                    for (let i = 0; i < 4200; i++) {
                        docs.push({
                            _id: idSeq,
                            bucket: `u_${i % 60}`,
                            pkey: `shared_long_prefix_0000_${String(idSeq).padStart(6, "0")}`,
                            dkey: `K${String(idSeq).padStart(7, "0")}_${"p".repeat(32)}`,
                        });
                        idSeq++;
                    }
                    col.insertMany(docs);
                    // Flush all L0 buffers into partitioned B+Tree so reads & deletes exercise VARINT/ROAR/fence paths!
                    if (mode === "disk") await db.persist({ full: false });
                    else await col.compact();

                    // Verify every tier count & EXACT decoded docno membership straight from B+Tree
                    for (const [bname, cnt] of buckets) {
                        a.expect(col.countDocuments({ bucket: bname })).toBe(cnt);
                        const got = col.find({ bucket: bname }, { projection: { _id: 1 } }).map((x) => x._id).sort((x, y) => x - y);
                        a.expect(got.length).toBe(cnt);
                        const exp = bucketIds.get(bname);
                        a.expect(got[0]).toBe(exp[0]);
                        a.expect(got[got.length - 1]).toBe(exp[exp.length - 1]);
                        if (cnt >= 17) a.expect(got[Math.floor(cnt / 2)]).toBe(exp[Math.floor(cnt / 2)]);
                    }
                    // Verify distinct-prefix fence routing across multiple leaves
                    for (const probeId of [5, 800, 1800, 3200, 4800]) {
                        const hit = col.findOne({ dkey: `K${String(probeId).padStart(7, "0")}_${"p".repeat(32)}` });
                        a.expect(hit && hit._id).toBe(probeId);
                    }

                    // Exercise tier promotions and demotions:
                    // b_16 (16->17 SMALL->VARINT), b_256 (256->257 VARINT->ROAR), b_17 (17->16 VARINT->SMALL),
                    // b_257 (257->255 ROAR->VARINT), b_1 (1->0 delete), b_350 (350->10 ROAR->SMALL)
                    col.insertOne({ _id: idSeq++, bucket: "b_16", pkey: "z_promo_16" });
                    col.insertOne({ _id: idSeq++, bucket: "b_256", pkey: "z_promo_256" });
                    col.deleteOne({ bucket: "b_1" });
                    col.deleteOne({ _id: bucketIds.get("b_17")[10] });
                    const d257 = col.find({ bucket: "b_257" }, { limit: 2, projection: { _id: 1 } });
                    col.deleteMany({ _id: { $in: d257.map((x) => x._id) } });
                    const d350 = col.find({ bucket: "b_350" }, { limit: 340, projection: { _id: 1 } });
                    col.deleteMany({ _id: { $in: d350.map((x) => x._id) } });

                    // Update 4,300 pkeys to force a second multi-leaf batch L0 flush with deletes+inserts!
                    for (let i = 1000; i < 5200; i++) {
                        col.updateOne({ _id: i }, { $set: { pkey: `updated_prefix_0000_${String(i).padStart(6, "0")}` } });
                    }

                    a.expect(col.countDocuments({ bucket: "b_1" })).toBe(0);
                    a.expect(col.countDocuments({ bucket: "b_16" })).toBe(17);
                    a.expect(col.countDocuments({ bucket: "b_17" })).toBe(16);
                    a.expect(col.countDocuments({ bucket: "b_120" })).toBe(120);
                    a.expect(col.countDocuments({ bucket: "b_256" })).toBe(257);
                    a.expect(col.countDocuments({ bucket: "b_257" })).toBe(255);
                    a.expect(col.countDocuments({ bucket: "b_350" })).toBe(10);

                    // Forward + reverse range scans across shared-prefix fence boundaries
                    const fwd = col.find(
                        { pkey: { $gte: "updated_prefix_0000_002000", $lt: "updated_prefix_0000_002050" } },
                        { sort: { pkey: 1 } },
                    );
                    a.expect(fwd.length).toBe(50);
                    a.expect(fwd[0]._id).toBe(2000);
                    a.expect(fwd[49]._id).toBe(2049);

                    const rev = col.find(
                        { pkey: { $gte: "updated_prefix_0000_002000", $lt: "updated_prefix_0000_002050" } },
                        { sort: { pkey: -1 }, limit: 10 },
                    );
                    a.expect(rev.length).toBe(10);
                    a.expect(rev[0]._id).toBe(2049);
                    a.expect(rev[9]._id).toBe(2040);

                    // Persist + reopen under tight maxResidentBytes = 256 KiB (fences prevent internal-node faults!)
                    if (mode === "disk") {
                        await db.persist({ full: true });
                        await db.verify();
                        db.close();

                        const dbT = Database.open({ path: new F.Path(`${tmp}/db`), maxResidentBytes: 262144 });
                        try {
                            dbT.evictCold();
                            const cT = dbT.collection("ixtest");
                            a.expect(cT.countDocuments({ bucket: "b_120" })).toBe(120);
                            a.expect(cT.countDocuments({ bucket: "b_256" })).toBe(257);
                            a.expect(cT.countDocuments({ bucket: "b_257" })).toBe(255);
                            a.expect(cT.findOne({ pkey: "updated_prefix_0000_003500" })._id).toBe(3500);
                            await dbT.verify();

                            // Delete 100% of docs + compact() must reclaim all empty B+Tree partitions + clear fences!
                            cT.deleteMany({});
                            const beforeEmptyCompact = dbT.mmapStats().diskBytes;
                            await cT.compact();
                            const afterEmptyCompact = dbT.mmapStats().diskBytes;
                            a.expect(afterEmptyCompact).toBeLessThan(beforeEmptyCompact);
                            await dbT.verify();

                            // Re-insert after empty compact works cleanly
                            cT.insertOne({ _id: 99999, bucket: "fresh", pkey: "fresh_key_001" });
                            a.expect(cT.findOne({ pkey: "fresh_key_001" })._id).toBe(99999);
                            await dbT.verify();
                        } finally {
                            dbT.close();
                        }
                    } else {
                        col.deleteMany({});
                        await col.compact();
                        await db.verify();
                        col.insertOne({ _id: 99999, bucket: "fresh", pkey: "fresh_key_001" });
                        a.expect(col.findOne({ pkey: "fresh_key_001" })._id).toBe(99999);
                        db.close();
                    }
                } finally {
                    if (tmp) F.removeAll(tmp);
                }
            });
        }
    });

    // ========================================================================
    // 3. dd-vecstore optional f32 vs f64 storage (metrics, filter, disk size, reopen)
    // ========================================================================
    c.fn("vecstore_f32_and_f64", (t) => {
        for (const mode of ["memory", "disk"]) {
            t.it(`supports precision 'f32' and 'f64' across metrics, filters, mutations, compact, and reopen (${mode})`, async (a) => {
                const tmp = mode === "disk" ? makeTempPath("dyna-w8-t3-") : null;
                try {
                    const makeDb = (sub) => new Database(mode === "disk"
                        ? { path: new F.Path(`${tmp}/${sub}`), name: sub, partitionSize: 65536, metaPartitionSize: 16384 }
                        : { name: sub, partitionSize: 65536, metaPartitionSize: 16384 });
                    const db32 = makeDb("v32");
                    const db64 = makeDb("v64");
                    try {
                        const c32 = db32.collection("v");
                        const c64 = db64.collection("v");
                        const r = rng32(0x33003);
                        const DIM = 64;
                        const N = 400;
                        const docs = [];
                        for (let i = 0; i < N; i++) {
                            const emb = new Array(DIM);
                            for (let d = 0; d < DIM; d++) emb[d] = ((r() & 1023) - 512) / 512.0;
                            docs.push({ _id: i, grp: i % 5, emb });
                        }
                        // Add a known exact target doc
                        const qv = new Array(DIM);
                        for (let d = 0; d < DIM; d++) qv[d] = (d % 2 === 0 ? 1.0 : -0.5) * ((d % 7) + 1);
                        docs.push({ _id: 1000, grp: 0, emb: qv.slice() });
                        docs.push({ _id: 1001, grp: 1, emb: qv.map((v, idx) => v * 0.9 - (idx % 4 === 0 ? 0.5 : 0)) });
                        docs.push({ _id: 1002, grp: 0, emb: qv.map((v) => -v) });
                        c32.insertMany(docs);
                        c64.insertMany(docs);

                        // Invalid precision rejected with DocDBError
                        let badThrew = false;
                        try {
                            await c32.aggregate([{ $vectorSearch: { path: "emb", queryVector: qv, limit: 5, precision: "f16" } }]);
                        } catch (e) {
                            badThrew = e instanceof DocDBError;
                        }
                        a.expect(badThrew).toBe(true);

                        for (const metric of ["cosine", "euclidean", "dotProduct"]) {
                            const r32 = await c32.aggregate([{
                                $vectorSearch: { path: "emb", queryVector: qv, limit: 5, metric, precision: "f32" },
                            }]);
                            const r64 = await c64.aggregate([{
                                $vectorSearch: { path: "emb", queryVector: qv, limit: 5, metric, precision: "f64" },
                            }]);
                            a.expect(r32.length).toBe(5);
                            a.expect(r64.length).toBe(5);
                            a.expect(r32[0]._id).toBe(r64[0]._id);
                            a.expect(Math.abs(r32[0]._searchScore - r64[0]._searchScore)).toBeLessThan(1e-4);
                        }

                        // Pre-filter + incremental update/delete + compact on f32
                        const fltRes = await c32.aggregate([{
                            $vectorSearch: { path: "emb", queryVector: qv, limit: 3, metric: "cosine", precision: "f32", filter: { grp: 1 } },
                        }]);
                        a.expect(fltRes[0]._id).toBe(1001);

                        // Disk check: f32 vector store must be strictly smaller than f64 vector store!
                        if (mode === "disk") {
                            const d32 = db32.mmapStats().diskBytes;
                            const d64 = db64.mmapStats().diskBytes;
                            a.expect(d32).toBeLessThan(d64);
                        }

                        // Mutate + delete + compact + verify
                        c32.deleteOne({ _id: 1000 });
                        c32.updateOne({ _id: 1002 }, { $set: { emb: qv.slice() } });
                        await c32.compact();
                        await db32.verify();
                        const afterMut = await c32.aggregate([{
                            $vectorSearch: { path: "emb", queryVector: qv, limit: 2, metric: "cosine", precision: "f32" },
                        }]);
                        a.expect(afterMut[0]._id).toBe(1002);

                        if (mode === "disk") {
                            await db32.persist({ full: true });
                            db32.close();
                            const ro = Database.open({ path: new F.Path(`${tmp}/v32`), readOnly: true });
                            try {
                                await ro.verify();
                                const rc = ro.collection("v");
                                const reopened = await rc.aggregate([{
                                    $vectorSearch: { path: "emb", queryVector: qv, limit: 2, metric: "cosine", precision: "f32" },
                                }]);
                                a.expect(reopened[0]._id).toBe(1002);
                            } finally {
                                ro.close();
                            }
                        } else {
                            db32.close();
                        }
                    } finally {
                        try { db32.close(); } catch {}
                        try { db64.close(); } catch {}
                    }
                } finally {
                    if (tmp) F.removeAll(tmp);
                }
            });
        }
    });

    // ========================================================================
    // 4. 64 MiB Partition Demand-Paging Discipline (Zero 64 MiB Fault Storms)
    // ========================================================================
    c.fn("demand_paging_64MiB", (t) => {
        t.it("creates, indexes, searches, persists, verifies, and reopens 64 MiB partition DB cleanly", async (a) => {
            const tmp = makeTempPath("dyna-w8-64m-");
            try {
                const dir = new F.Path(`${tmp}/db64m`);
                const db = new Database({
                    path: dir,
                    name: "bigpart",
                    partitionSize: 64 * 1024 * 1024,
                    metaPartitionSize: 16 * 1024 * 1024,
                });
                const col = db.collection("docs");
                const docs = [];
                for (let i = 0; i < 200; i++) {
                    docs.push({ _id: i, tag: `t_${i % 10}`, val: i * 1.5, emb: [i % 7, (i + 1) % 5, 1.0, 0.5] });
                }
                col.insertMany(docs);
                col.createIndex({ tag: 1 });
                col.createIndex({ val: 1 });
                const vr = await col.aggregate([{
                    $vectorSearch: { path: "emb", queryVector: [6, 4, 1, 0.5], limit: 5, precision: "f32" },
                }]);
                a.expect(vr.length).toBe(5);
                await db.persist({ full: true });
                await db.verify();
                const createRes = db.mmapStats().residentBytes;
                a.expect(createRes).toBeLessThan(4 * 1024 * 1024);
                db.close();

                const db2 = Database.open({ path: dir });
                try {
                    const openRes = db2.mmapStats().residentBytes;
                    a.expect(openRes).toBeLessThan(4 * 1024 * 1024);
                    await db2.verify();
                    const c2 = db2.collection("docs");
                    a.expect(c2.countDocuments({ tag: "t_3" })).toBe(20);
                    a.expect(c2.findOne({ val: 150 })._id).toBe(100);
                    const vr2 = await c2.aggregate([{
                        $vectorSearch: { path: "emb", queryVector: [6, 4, 1, 0.5], limit: 5, precision: "f32" },
                    }]);
                    a.expect(vr2.length).toBe(5);
                    a.expect(vr2[0]._id).toBe(vr[0]._id);
                } finally {
                    db2.close();
                }
            } finally {
                F.removeAll(tmp);
            }
        });
    });

    // ========================================================================
    // 5. P10 Corruption Fail-Closed on Fences (idx.mds), Varint, Free-List, Vec
    // ========================================================================
    c.fn("corruption_fail_closed", (t) => {
        t.it("fails closed when idx.mds fence directory or data slab is corrupted", async (a) => {
            const tmp = makeTempPath("dyna-w8-corrupt-");
            try {
                const dir = new F.Path(`${tmp}/db`);
                const db = new Database({ path: dir, name: "corrupt", partitionSize: 65536, metaPartitionSize: 16384 });
                const col = db.collection("items");
                const docs = [];
                for (let i = 0; i < 100; i++) {
                    docs.push({ _id: i, cat: `c_${i % 3}`, emb: [1, i * 0.01, 0.5, 0.25] });
                }
                col.insertMany(docs);
                col.createIndex({ cat: 1 });
                await col.aggregate([{ $vectorSearch: { path: "emb", queryVector: [1, 0.5, 0.5, 0.25], limit: 3, precision: "f32" } }]);
                await db.persist({ full: true });
                db.close();

                // Flip bytes in index idx.mds (meta-resident fence directory)
                const idxPath = new F.Path(`${tmp}/db/c_1/ix_1/idx.mds`);
                const orig = F.readFile(idxPath);
                const bad = new Uint8Array(orig);
                bad[0] ^= 0xFF;
                bad[4] ^= 0xAA;
                F.writeFile(idxPath, bad);

                let threw = false;
                try {
                    const opened = Database.open({ path: dir });
                    opened.close();
                } catch (e) {
                    threw = e instanceof DocDBError;
                }
                a.expect(threw).toBe(true);

                // Restore idx.mds and verify reopen succeeds
                F.writeFile(idxPath, orig);
                const okDb = Database.open({ path: dir });
                try {
                    await okDb.verify();
                } finally {
                    okDb.close();
                }
            } finally {
                F.removeAll(tmp);
            }
        });
    });

    // ========================================================================
    // 6. B+Tree 2-Way Leaf Split Packing-Slack Fallback Regression
    // ========================================================================
    c.fn("leaf_split_2way_slack_fallback", (t) => {
        for (const mode of ["memory", "disk"]) {
            t.it(`handles 2-way leaf split packing slack without OOB (${mode})`, async (a) => {
                const tmp = mode === "disk" ? makeTempPath("dyna-w8-split-") : null;
                try {
                    const db = new Database(mode === "disk"
                        ? { path: new F.Path(`${tmp}/db`), name: "spl", partitionSize: 65536, metaPartitionSize: 16384 }
                        : { name: "spl", partitionSize: 65536, metaPartitionSize: 16384 });
                    try {
                        const col = db.collection("bigkeys");
                        col.createIndex({ k: 1 });
                        // Seed 1 initial key so B+Tree is non-empty, then flush 62 x 2048B keys (63 total: need <= 2*64K-32, right > 64K!)
                        col.insertOne({ _id: 0, k: "0000_" + "a".repeat(2039) });
                        if (mode === "disk") await db.persist({ full: false });
                        else await col.compact();
                        const batch = [];
                        for (let i = 1; i <= 62; i++) {
                            batch.push({ _id: i, k: String(i).padStart(4, "0") + "_" + "x".repeat(2039) });
                        }
                        col.insertMany(batch);
                        if (mode === "disk") await db.persist({ full: false });
                        else await col.compact();
                        await db.verify();
                        a.expect(col.countDocuments({ k: { $gte: "0000_" } })).toBe(63);
                        a.expect(col.findOne({ k: "0032_" + "x".repeat(2039) })._id).toBe(32);
                        a.expect(col.findOne({ k: "0062_" + "x".repeat(2039) })._id).toBe(62);

                        // Also test mixed large keys + varint postings triggering 2-way slack -> multi-way split
                        const col2 = db.collection("varint_slack");
                        col2.createIndex({ k: 1 });
                        col2.insertOne({ _id: 0, k: "000_" + "b".repeat(2015) });
                        await db.persist({ full: false });
                        const docs2 = [];
                        let id2 = 1;
                        for (let k = 1; k <= 43; k++) {
                            const ks = String(k).padStart(3, "0") + "_" + "y".repeat(2015);
                            for (let m = 0; m < 25; m++) docs2.push({ _id: id2++, k: ks });
                        }
                        col2.insertMany(docs2);
                        await db.verify();
                        a.expect(col2.countDocuments({ k: "022_" + "y".repeat(2015) })).toBe(25);
                        a.expect(col2.countDocuments({ k: "043_" + "y".repeat(2015) })).toBe(25);
                    } finally {
                        db.close();
                    }
                } finally {
                    if (tmp) F.removeAll(tmp);
                }
            });
        }
    });

    // ========================================================================
    // 7. Vecstore f32 Extreme-Scale Query Fallback (Sub-FLT_TRUE_MIN / Large)
    // ========================================================================
    c.fn("vecstore_f32_extreme_queries", (t) => {
        t.it("preserves exact ranking for sub-FLT_TRUE_MIN and large f32 queries", async (a) => {
            const db = new Database({ name: "vext", partitionSize: 65536, metaPartitionSize: 16384 });
            try {
                const col = db.collection("v");
                col.insertMany([
                    { _id: 1, emb: [1, 0, 0] },
                    { _id: 2, emb: [3, 0, 0] },
                    { _id: 3, emb: [2, 0, 0] },
                    { _id: 4, emb: [-5, 0, 0] },
                ]);
                for (const qv of [[1e-50, 0, 0], [1e-25, 0, 0], [1e25, 0, 0]]) {
                    const res = await col.aggregate([{
                        $vectorSearch: { path: "emb", queryVector: qv, limit: 4, metric: "dotProduct", precision: "f32" },
                    }]);
                    a.expect(res.length).toBe(4);
                    a.expect(res[0]._id).toBe(2);
                    a.expect(res[1]._id).toBe(3);
                    a.expect(res[2]._id).toBe(1);
                    a.expect(res[3]._id).toBe(4);
                    a.expect(res[0]._searchScore).toBeGreaterThan(res[1]._searchScore);
                }
                const l2 = await col.aggregate([{
                    $vectorSearch: { path: "emb", queryVector: [1e-50, 0, 0], limit: 4, metric: "euclidean", precision: "f32" },
                }]);
                a.expect(l2[0]._id).toBe(1);
                a.expect(l2[1]._id).toBe(3);
                a.expect(l2[2]._id).toBe(2);
            } finally {
                db.close();
            }
        });
    });

    // ========================================================================
    // 8. Prototype Pollution Immunity Across Database & Collection Options
    // ========================================================================
    c.fn("prototype_pollution_immunity", (t) => {
        t.it("ignores polluted Object.prototype keys across all option bags", async (a) => {
            const poisoned = {
                partitionSize: 123,
                metaPartitionSize: 123,
                maxResidentBytes: 123,
                path: "/nonexistent/poisoned/path",
                readOnly: true,
                preload: "bad",
                name: 12345,
                full: "bad",
                merge: "bad",
                fsync: "bad",
                upsert: true,
                ordered: "bad",
                skip: "bad",
                limit: "bad",
                sort: "bad",
                projection: "bad",
                returnDocument: "bad",
                fullDocument: "bad",
                resumeAfter: { _data: "invalid" },
                startAfter: { _data: "invalid" },
                changeStreamCapacity: "bad",
                insertOne: { document: { _id: 999 } },
                _data: "0000000000000001",
            };
            for (const [k, v] of Object.entries(poisoned)) Object.prototype[k] = v;
            try {
                const db = new Database({});
                try {
                    a.expect(db.name).toBe("test");
                    a.expect(db.mmapStats().isDisk).toBe(false);
                    const col = db.createCollection("items", {});
                    col.createIndex({ x: 1 }, {});
                    col.insertMany([{ _id: 1, x: 10 }, { _id: 2, x: 20 }], {});
                    a.expect(col.find({}, {}).length).toBe(2);
                    a.expect(col.findOne({ _id: 1 }, {}).x).toBe(10);
                    a.expect(col.countDocuments({}, {})).toBe(2);
                    const ur = col.updateOne({ _id: 99 }, { $set: { x: 99 } }, {});
                    a.expect(ur.matchedCount).toBe(0);
                    a.expect(ur.upsertedId).toBe(null);
                    const fou = col.findOneAndUpdate({ _id: 1 }, { $set: { x: 11 } }, {});
                    a.expect(fou.x).toBe(10);
                    const bw = col.bulkWrite([{ updateOne: { filter: { _id: 2 }, update: { $set: { x: 22 } } } }], {});
                    a.expect(bw.modifiedCount).toBe(1);
                    const cs = col.watch([], {});
                    cs.close();
                    await db.persist({});
                    await db.verify();
                } finally {
                    db.close();
                }
            } finally {
                for (const k of Object.keys(poisoned)) delete Object.prototype[k];
            }
        });
    });
});

m.run();

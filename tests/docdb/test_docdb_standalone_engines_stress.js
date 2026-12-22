// covers: contract dyna:docdb.Database -- all 4 standalone DocDB engines (dd-ds, dd-id, dd-mx, dd-vs) + dd-cat-sys: multi-collection tight maxResidentBytes, per-engine 1-byte corruption fail-closed, dual-open lock, concurrent async, and non-tmpfs real-FS fallocate path
import { suite } from "../lib/kit.js";
import * as D from "dyna:docdb";
import * as F from "dyna:file";
import * as S from "dyna:sys";
import { sanScale } from "../lib/parametric.js";

const { Path } = F;
const t = suite("docdb-standalone-engines-stress");
const tmpRoot = F.makeTempDir("dyna-docdb-standalone-");
const workFsDir = new Path(`.obj/docdb-realfs-test-${S.pid()}-${Date.now()}`);
let seq = 0;
const mkDir = (tag) => new Path(`${tmpRoot}/${tag}_${seq++}`);

t.after(() => {
    F.removeAll(tmpRoot);
    try { F.removeAll(workFsDir); } catch (_) {}
});

function copyTree(src, dst) {
    F.makeDir(dst, { recursive: true });
    for (const ent of F.readDir(src)) {
        const sp = src.join(ent.name);
        const dp = dst.join(ent.name);
        if (ent.isDir) {
            copyTree(sp, dp);
        } else if (ent.isFile) {
            F.writeFile(dp, F.readBytes(sp));
        }
    }
    return dst;
}

function findFileRecursive(root, pred) {
    for (const ent of F.readDir(root)) {
        const p = root.join(ent.name);
        if (ent.isDir) {
            const hit = findFileRecursive(p, pred);
            if (hit) return hit;
        } else if (ent.isFile && pred(String(p), ent.name)) {
            return p;
        }
    }
    return null;
}

function flipByte(p, offset) {
    const buf = F.readBytes(p);
    const idx = Math.min(offset, buf.length - 1);
    buf[idx] ^= 0xff;
    F.writeFile(p, buf);
}

t.test("multi-collection standalone engines under tight maxResidentBytes + per-engine corruption fail-closed", async (a) => {
    const dbPath = mkDir("multi_coll_db");
    const db = new D.Database({
        name: "standalone_stress",
        path: dbPath,
        partitionSize: 65536,
        metaPartitionSize: 16384,
        maxResidentBytes: 2 * 1024 * 1024,
    });

    const N = sanScale(250, 90);
    const colls = [];
    for (let c = 0; c < 5; c++) {
        const coll = db.createCollection(`coll_${c}`);
        coll.createIndex({ cat: 1, rank: -1 });
        coll.createIndex({ code: 1 }, { unique: true });
        colls.push(coll);

        const docs = [];
        for (let i = 0; i < N; i++) {
            const angle = (i + c * 17) * 0.07;
            docs.push({
                _id: i % 2 === 0 ? `str_id_${c}_${String(i).padStart(5, "0")}` : i,
                cat: `cat_${i % 6}`,
                rank: (i * 31 + c) % 500,
                code: `C${c}-${i}`,
                payload: i % 15 === 0 ? "P".repeat(4096) : `small_${i}`,
                vec: [Math.cos(angle), Math.sin(angle), (c + 1) / 5, ((i % 10) + 1) / 10],
                text: `docdb standalone engine collection_${c} item_${i % 20}`,
            });
        }
        coll.insertMany(docs);
        // Trigger f32 (even collections) or f64 (odd collections) persisted vector store creation
        const prec = (c % 2 === 0) ? "f32" : "f64";
        const vres = await coll.aggregate([{
            $vectorSearch: { path: "vec", queryVector: [1, 0, (c + 1) / 5, 0.5], limit: 5, metric: "cosine", precision: prec },
        }]);
        a.eq(vres.length, 5, `coll_${c} vectorSearch(${prec}) returned 5`);
    }

    // Mutate + delete across all 5 collections to exercise all 4 stores (dd-ds, dd-id, dd-mx, dd-vs)
    for (let c = 0; c < 5; c++) {
        const coll = colls[c];
        coll.updateOne({ _id: 1 }, { $set: { rank: 9999, vec: [1, 0, 0, 0] } });
        coll.deleteOne({ _id: 3 });
        await coll.compact();
    }

    // Concurrent async queries + verify + persist across collections
    const jobs = [];
    for (let c = 0; c < 5; c++) {
        const prec = (c % 2 === 0) ? "f32" : "f64";
        jobs.push(colls[c].aggregate([
            { $vectorSearch: { path: "vec", queryVector: [1, 0, 0, 0], limit: 3, metric: "cosine", precision: prec } },
        ]));
        jobs.push(colls[c].aggregate([
            { $match: { cat: "cat_0" } },
            { $group: { _id: "$cat", total: { $sum: "$rank" }, cnt: { $sum: 1 } } },
        ]));
    }
    const results = await Promise.all(jobs);
    for (let c = 0; c < 5; c++) {
        a.eq(results[c * 2][0]._id, 1, `coll_${c} updated vector doc is top hit`);
        a.ok(results[c * 2 + 1][0].cnt > 0, `coll_${c} grouped count > 0`);
    }
    await db.verify();
    await db.persist({ full: true });
    db.evictCold();

    // Dual-open writable lock MUST fail closed while db is open
    a.throws(() => D.Database.open({ path: dbPath }), undefined, "dual writable Database.open rejected");
    db.close();

    // Writable reopen -> verify -> mutate -> persist -> read-only reopen
    const rw = D.Database.open({ path: dbPath });
    a.eq(rw.listCollections().length, 5, "all 5 collections reopened");
    for (let c = 0; c < 5; c++) {
        const rc = rw.collection(`coll_${c}`);
        a.eq(rc.countDocuments(), N - 1, `coll_${c} reopened count`);
        a.eq(rc.findOne({ _id: 1 }).rank, 9999, `coll_${c} updated rank persisted`);
        a.eq(rc.findOne({ _id: 3 }), null, `coll_${c} deleted doc absent`);
        rc.insertOne({ _id: 999999, cat: "cat_new", rank: 1, code: `NEW-${c}`, vec: [0, 1, 0, 0], text: "reopened" });
    }
    await rw.persist({ full: true });
    await rw.verify();
    rw.close();

    const ro = D.Database.open({ path: dbPath, readOnly: true, preload: true });
    for (let c = 0; c < 5; c++) {
        const rc = ro.collection(`coll_${c}`);
        a.eq(rc.countDocuments(), N, `coll_${c} ro final count`);
        a.eq(rc.findOne({ _id: 999999 }).code, `NEW-${c}`, `coll_${c} post-reopen insert persisted`);
    }
    await ro.verify();
    ro.close();

    // Per-engine 1-byte corruption fail-closed (all 5 standalone DocDB storage components!)
    const targets = [
        ["dd-cat-sys (db.mds)", (full, name) => name === "db.mds", 16],
        ["dd-ds (docs slab)", (full, name) => full.includes("/docs/") && name.endsWith(".part"), 64],
        ["dd-id (id slab)", (full, name) => full.includes("/id/") && name.endsWith(".part"), 64],
        ["dd-mx (ix slab)", (full, name) => full.includes("/ix_") && name.endsWith(".part"), 64],
        ["dd-vs (vec slab)", (full, name) => full.includes("/vec_") && name.endsWith(".part"), 64],
    ];
    for (const [label, pred, off] of targets) {
        const cloned = copyTree(dbPath, mkDir(`corrupt_${seq}`));
        const victim = findFileRecursive(cloned, pred);
        a.ok(victim !== null, `located victim file for ${label}`);
        flipByte(victim, off);
        let failed = false;
        let opened = null;
        try {
            opened = D.Database.open({ path: cloned, readOnly: true });
            await opened.verify();
        } catch (_) {
            failed = true;
        } finally {
            if (opened) opened.close();
        }
        a.eq(failed, true, `${label} 1-byte corruption fails closed`);
    }
});

t.test("non-tmpfs workspace filesystem fallocate + 64 MiB sparse DocDB path", async (a) => {
    F.makeDir(workFsDir, { recursive: true });
    const p = workFsDir.join("docdb_64m");
    const db = new D.Database({
        name: "realfs_64m",
        path: p,
        partitionSize: 64 * 1024 * 1024,
        metaPartitionSize: 65536,
    });
    const c = db.createCollection("items");
    c.createIndex({ k: 1 });
    for (let i = 0; i < 40; i++) {
        c.insertOne({ _id: i, k: i % 7, vec: [i, 1, 0, 0] });
    }
    const vr = await c.aggregate([{ $vectorSearch: { path: "vec", queryVector: [39, 1, 0, 0], limit: 3, metric: "euclidean" } }]);
    a.eq(vr[0]._id, 39, "real-fs 64MiB vectorSearch exact hit");
    await db.persist({ full: true });
    await db.verify();
    a.ok(db.mmapStats().residentBytes < 16 * 1024 * 1024,
        `real-fs 64MiB DocDB stays sparse (got ${db.mmapStats().residentBytes})`);
    db.close();

    const ro = D.Database.open({ path: p, readOnly: true });
    a.eq(ro.collection("items").countDocuments(), 40, "real-fs DocDB reopened count");
    await ro.verify();
    ro.close();
});

await t.run();

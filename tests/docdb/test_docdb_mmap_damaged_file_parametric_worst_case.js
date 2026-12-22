// covers: contract dyna:docdb.Database -- Database.open refuses any corrupted or truncated catalog/part/large file
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as D from "dyna:docdb";
import * as F from "dyna:file";

const t = suite("docdb-mmap-damaged-file-worst-case");
const dir = F.makeTempDir("dyna-docdb-dmg-");
t.after(() => F.removeAll(dir));

function collectFiles(root, rel = "") {
    const out = [];
    for (const ent of F.readDir(root)) {
        if (ent.name === "." || ent.name === ".." || ent.name.endsWith(".lock"))
            continue;
        const full = root + "/" + ent.name;
        const r = rel ? rel + "/" + ent.name : ent.name;
        if (ent.isDir) {
            out.push(...collectFiles(full, r));
        } else {
            out.push({ full, rel: r });
        }
    }
    return out;
}

t.test("every byte flip or truncation across catalog, docs, large docs, _id, B+Tree, and vecstore fails closed",
    async (a) => {
        const dbPath = new F.Path(dir + "/db");
        const db = new D.Database({ name: "dmg", path: dbPath, partitionSize: 65536, metaPartitionSize: 16384 });
        const items = db.createCollection("items");
        // Insert packed docs (incl. wide 24-field docs that build hash16 field index) + oversized >16KiB large doc
        for (let i = 0; i < 300; i++) {
            const doc = {
                _id: i,
                cat: "c" + (i % 7),
                score: i * 1.5,
                tags: ["t" + (i % 5), "u" + (i % 3)],
                emb: [Math.sin(i), Math.cos(i), (i % 10) / 10, 1.0],
                bigKey: "K".repeat(i % 20 === 0 ? 600 : 12) + i,
            };
            if (i % 10 === 0) {
                for (let f = 0; f < 22; f++)
                    doc["wf" + f] = "val_" + i + "_" + f;
            }
            items.insertOne(doc);
        }
        // Oversized document (> 64 KiB partitionSize) -> forces large_*.mds file!
        const hugeStr = "H".repeat(72000);
        items.insertOne({ _id: 9999, cat: "huge", score: 9999, emb: [1, 0, 0, 0], payload: hugeStr });
        items.createIndex({ cat: 1, score: -1 });
        items.createIndex({ bigKey: 1 }, { unique: true });
        items.createIndex({ tags: 1 });
        // Trigger persisted vector store creation
        const vr0 = await items.aggregate([
            { $vectorSearch: { path: "emb", queryVector: [1, 0, 0, 0], limit: 3, metric: "cosine" } },
        ]);
        a.eq(vr0.length, 3, "initial vectorSearch hits");
        await db.persist({ full: true });
        db.close();

        const files = collectFiles(String(dbPath));
        const hasCatalog = files.some((f) => f.rel === "db.mds");
        const hasDocPart = files.some((f) => f.rel.includes("/docs/") && f.rel.endsWith(".part"));
        const hasLarge = files.some((f) => f.rel.includes("/docs/large_") && f.rel.endsWith(".mds"));
        const hasIdPart = files.some((f) => f.rel.includes("/id/") && f.rel.endsWith(".part"));
        const hasIxPart = files.some((f) => f.rel.includes("/ix_") && f.rel.endsWith(".part"));
        const hasVecPart = files.some((f) => f.rel.includes("/vec_") && f.rel.endsWith(".part"));
        a.ok(hasCatalog, "has db.mds");
        a.ok(hasDocPart, "has docs/*.part");
        a.ok(hasLarge, "has docs/large_*.mds");
        a.ok(hasIdPart, "has id/*.part");
        a.ok(hasIxPart, "has ix_*/*.part");
        a.ok(hasVecPart, "has vec_*/*.part");

        // Sanity open before damage
        {
            const chk = D.Database.open({ path: dbPath });
            await chk.verify();
            chk.close();
        }

        const samplesPerFile = sanScale(24, 8);
        for (const f of files) {
            const good = F.readBytes(f.full);
            a.ok(good.length > 0, "non-empty file: " + f.rel);
            const isMeta = f.rel.endsWith("/meta.mds");
            const offsets = [];
            if (isMeta) {
                // Dual-slot A/B superblocks: flipping BOTH slots (0..4095 & 4096..8191) MUST reject;
                // flipping block directory (8192..) and SLAB/PART meta blocks (16384..) MUST reject!
                for (let at = 0; at < Math.min(4096, good.length); at += Math.max(1, Math.floor(4096 / samplesPerFile)))
                    offsets.push({ at, pairAB: true });
                if (good.length > 8192) offsets.push({ at: 8192, pairAB: false });
                if (good.length > 16384) offsets.push({ at: 16384, pairAB: false });
                if (good.length > 32768) offsets.push({ at: 32768, pairAB: false });
            } else {
                const step = Math.max(1, Math.floor(good.length / samplesPerFile));
                for (let at = 0; at < good.length; at += step)
                    offsets.push({ at, pairAB: false });
            }
            for (const item of offsets) {
                const { at, pairAB } = item;
                const bad = good.slice();
                bad[at] ^= 0x5a;
                if (pairAB && at + 4096 < bad.length)
                    bad[at + 4096] ^= 0x5a;
                F.writeFile(f.full, bad);
                let rwErr = null;
                try {
                    const d = D.Database.open({ path: dbPath });
                    d.close();
                } catch (e) { rwErr = e; }
                a.ok(rwErr instanceof D.DocDBError && (rwErr.code === 100004 || rwErr.code === 100005),
                    "rw open must fail with DataCorruption/DirtyShutdown on flipped byte " + at + " in " + f.rel + ": " + rwErr);
                let roErr = null;
                try {
                    const d = D.Database.open({ path: dbPath, readOnly: true });
                    d.close();
                } catch (e) { roErr = e; }
                a.ok(roErr instanceof D.DocDBError && (roErr.code === 100004 || roErr.code === 100005),
                    "ro open must fail with DataCorruption/DirtyShutdown on flipped byte " + at + " in " + f.rel + ": " + roErr);
            }
            // Truncation tests: 0, 1, half, len - 1
            for (const tlen of [0, 1, Math.floor(good.length / 2), good.length - 1]) {
                F.writeFile(f.full, good.slice(0, tlen));
                a.throws(() => {
                    const d = D.Database.open({ path: dbPath });
                    d.close();
                }, D.DocDBError, "rw open must fail on truncate(" + tlen + ") in " + f.rel);
                a.throws(() => {
                    const d = D.Database.open({ path: dbPath, readOnly: true });
                    d.close();
                }, D.DocDBError, "ro open must fail on truncate(" + tlen + ") in " + f.rel);
            }
            // Missing/deleted file + trailing appended garbage tests
            F.remove(f.full);
            a.throws(() => {
                const d = D.Database.open({ path: dbPath });
                d.close();
            }, D.DocDBError, "rw open must fail on missing " + f.rel);
            const appended = new Uint8Array(good.length + 17);
            appended.set(good, 0);
            appended.fill(0xab, good.length);
            if (f.rel === "db.mds" || f.rel.endsWith(".mds")) {
                F.writeFile(f.full, appended);
                a.throws(() => {
                    const d = D.Database.open({ path: dbPath });
                    d.close();
                }, D.DocDBError, "rw open must fail on trailing garbage in " + f.rel);
            }
            F.writeFile(f.full, good);
        }

        // Cross-store file swap: swap two index meta.mds files -> must fail closed!
        const ixMetas = files.filter((f) => f.rel.includes("/ix_") && f.rel.endsWith("/meta.mds"));
        if (ixMetas.length >= 2) {
            const b0 = F.readBytes(ixMetas[0].full);
            const b1 = F.readBytes(ixMetas[1].full);
            F.writeFile(ixMetas[0].full, b1);
            F.writeFile(ixMetas[1].full, b0);
            a.throws(() => {
                const d = D.Database.open({ path: dbPath });
                d.close();
            }, D.DocDBError, "open must fail on swapped index meta.mds files");
            F.writeFile(ixMetas[0].full, b0);
            F.writeFile(ixMetas[1].full, b1);
        }

        // Post-open db.verify() and coll.verify() MUST reject with DataCorruption (100004) on cold-slab & large-doc corruption!
        const largeFile = files.find((f) => f.rel.includes("/docs/large_") && f.rel.endsWith(".mds"));
        a.ok(largeFile, "found large_*.mds for post-open verify test");
        const goodLarge = F.readBytes(largeFile.full);
        {
            const live = D.Database.open({ path: dbPath });
            live.evictCold();
            const badLarge = goodLarge.slice();
            // Flip 'H' (0x48) -> 'I' (0x49): still valid UTF-8/BSON so ONLY data_crc32c catches silent corruption!
            badLarge[badLarge.length - 10] ^= 0x01;
            F.writeFile(largeFile.full, badLarge);
            let e1 = null;
            try { await live.verify(); } catch (e) { e1 = e; }
            a.ok(e1 instanceof D.DocDBError && e1.code === 100004 && e1.codeName === "DataCorruption",
                "db.verify() rejects DataCorruption (100004) on post-open large-doc corruption: " + e1);
            let e2 = null;
            try { await live.collection("items").verify(); } catch (e) { e2 = e; }
            a.ok(e2 instanceof D.DocDBError && e2.code === 100004 && e2.codeName === "DataCorruption",
                "coll.verify() rejects DataCorruption (100004) on post-open large-doc corruption: " + e2);
            F.writeFile(largeFile.full, goodLarge);
            await live.verify();
            // Also corrupt a cold .part slab file on disk after evictCold -> verify() must reject 100004!
            const docPart = files.find((f) => f.rel.includes("/docs/") && f.rel.endsWith(".part"));
            a.ok(docPart, "found docs/*.part for post-open verify test");
            const goodPart = F.readBytes(docPart.full);
            live.evictCold();
            const badPart = goodPart.slice();
            badPart[64] ^= 0x55;
            F.writeFile(docPart.full, badPart);
            let e3 = null;
            try { await live.verify(); } catch (e) { e3 = e; }
            a.ok(e3 instanceof D.DocDBError && e3.code === 100004 && e3.codeName === "DataCorruption",
                "db.verify() rejects DataCorruption (100004) on post-open .part corruption: " + e3);
            F.writeFile(docPart.full, goodPart);
            await live.verify();
            live.close();
        }

        // After restoring all bytes, open + verify + queries + vectorSearch must succeed cleanly!
        const ok = D.Database.open({ path: dbPath });
        await ok.verify();
        const c = ok.collection("items");
        a.eq(c.countDocuments(), 301, "restored doc count");
        a.eq(c.findOne({ _id: 9999 }).payload.length, 72000, "restored oversized doc");
        a.eq(c.findOne({ _id: 100 }).wf19, "val_100_19", "restored wide doc");
        const vr1 = await c.aggregate([
            { $vectorSearch: { path: "emb", queryVector: [1, 0, 0, 0], limit: 3, metric: "cosine" } },
        ]);
        a.eq(vr1[0]._id, vr0[0]._id, "restored vectorSearch top-1 matches");
        ok.close();
    });

await t.run();

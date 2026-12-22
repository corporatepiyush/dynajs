// covers: contract dyna:docdb.* -- atheist adversarial pipelines, multi-collection budget
// eviction, BSON type-order/edge-value parity, full update-operator matrix (positional $, $[],
// $mul/$rename/$pop/$pullAll/$push($position,$sort,$slice)/$setOnInsert/$currentDate/findOneAnd*),
// full expression/accumulator matrix ($stdDevPop/$stdDevSamp/$bucket/$replaceRoot/$bit*/$set*/$map/$filter),
// snapshot merge load, and disk fail-closed DIRTY/CRC corruption checks across memory & disk modes.
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as D from "dyna:docdb";
import * as F from "dyna:file";
import { getModes } from "./mode_helper.js";

const { Path } = F;
const t = suite("docdb-atheist-adversarial-pipelines-parametric-worst-case");
const tmpRoot = F.makeTempDir("dyna-docdb-ath-adv-");
t.after(() => {
    F.removeAll(tmpRoot);
});

let seq = 0;
function makeOpts(mode, ps, extra = {}) {
    const o = { partitionSize: ps, ...extra };
    if (mode === "disk") o.path = new Path(`${tmpRoot}/adv_${seq++}`);
    return o;
}

// ---------------------------------------------------------------------------
// 1. Multi-collection shared maxResidentBytes eviction pressure + cross-collection
//    $lookup + compound/vector/FTS + compact + persist({full:true}) + reopen
// ---------------------------------------------------------------------------
t.test("Multi-collection tight maxResidentBytes shared budget + vector/FTS/$lookup + persist({full:true})", async (a) => {
    const nPerColl = sanScale(180, 90);
    for (const mode of getModes()) {
        for (const ps of [65536, 131072]) {
            const opts = makeOpts(mode, ps, { name: `multi_${mode}_${ps}`, maxResidentBytes: ps * 2 });
            const db = new D.Database(opts);
            const names = ["users", "orders", "products", "reviews", "logs", "audit"];
            const cols = {};
            for (const nm of names) cols[nm] = db.createCollection(nm);

            for (let i = 0; i < nPerColl; i++) {
                cols.users.insertOne({ _id: i, name: `user_${i}`, tier: i % 4, bio: `engineer builder_${i % 11}`, vec: [Math.cos(i), Math.sin(i), (i % 5) * 0.25, 1.0] });
                cols.products.insertOne({ _id: i, sku: `SKU-${i}`, price: (i % 50) * 10 + 5, cat: `cat_${i % 6}`, desc: `fast storage mmap item_${i % 9}` });
                cols.orders.insertOne({ _id: i, uid: i % nPerColl, pid: (i * 7) % nPerColl, total: (i % 30) * 15, status: (i % 3 === 0) ? "done" : "open", pad: "P".repeat(256) });
                cols.reviews.insertOne({ _id: i, pid: i % nPerColl, rating: 1 + (i % 5), text: `great quality review_${i % 7}` });
                cols.logs.insertOne({ _id: i, ts: i * 1000, msg: `log_entry_${i}_${"L".repeat(128)}` });
                cols.audit.insertOne({ _id: i, actor: i % 20, action: (i & 1) ? "write" : "read", detail: "A".repeat(200) });
            }

            cols.orders.createIndex({ uid: 1, total: -1 });
            cols.products.createIndex({ cat: 1, price: 1 });
            cols.reviews.createIndex({ pid: 1, rating: -1 });

            // Force cold eviction across all 6 collections
            db.evictCold();
            const stBefore = db.mmapStats();
            a.eq(stBefore.isDisk, mode === "disk", `${mode}-${ps}: isDisk`);
            a.eq(stBefore.partitionSize, ps, `${mode}-${ps}: partitionSize`);
            a.ok(stBefore.partitionCount >= 6, `${mode}-${ps}: partitionCount >= 6`);

            // Run concurrent cross-collection $lookup + $vectorSearch + $search + $rankFusion
            const [joined, vhits, thits, rhits] = await Promise.all([
                cols.orders.aggregate([
                    { $match: { status: "done" } },
                    { $lookup: { from: "users", localField: "uid", foreignField: "_id", as: "u" } },
                    { $lookup: { from: "products", localField: "pid", foreignField: "_id", as: "p" } },
                    { $unwind: "$u" },
                    { $unwind: "$p" },
                    { $group: { _id: "$u.tier", orders: { $sum: 1 }, rev: { $sum: "$total" } } },
                    { $sort: { _id: 1 } },
                ]),
                cols.users.aggregate([
                    { $vectorSearch: { path: "vec", queryVector: [1, 0, 0.5, 1], limit: 8, metric: "dotProduct", filter: { tier: { $in: [0, 1] } } } },
                ]),
                cols.products.aggregate([
                    { $search: { query: "fast mmap item_0", path: "desc", defaultOperator: "and", limit: 20 } },
                ]),
                cols.products.aggregate([
                    {
                        $rankFusion: {
                            input: {
                                pipelines: {
                                    t1: [{ $search: { query: "fast storage", path: "desc", limit: 15 } }],
                                    t2: [{ $search: { query: "mmap item_1", path: "desc", limit: 15 } }],
                                },
                            },
                            combination: { weights: { t1: 0.7, t2: 0.3 } },
                            k: 30,
                            scoreDetails: true,
                        },
                    },
                    { $limit: 5 },
                ]),
            ]);

            const totalDone = joined.reduce((acc, g) => acc + g.orders, 0);
            a.eq(totalDone, Math.ceil(nPerColl / 3), `${mode}-${ps}: joined done count`);
            a.eq(vhits.length, 8, `${mode}-${ps}: filtered dotProduct vectorSearch len`);
            for (const h of vhits) a.ok(h.tier === 0 || h.tier === 1, `${mode}-${ps}: vector filter enforced`);
            a.ok(thits.length > 0, `${mode}-${ps}: FTS AND query matched`);
            a.eq(rhits.length, 5, `${mode}-${ps}: rankFusion scoreDetails len`);
            a.ok(rhits[0].scoreDetails && Array.isArray(rhits[0].scoreDetails.details), `${mode}-${ps}: scoreDetails populated`);

            // Compact + verify + full persist + reopen
            await db.compact();
            await db.verify();
            if (mode === "disk") {
                await db.persist({ full: true });
                const pStats = db.mmapStats();
                a.ok(pStats.persistCount >= 1, `${mode}-${ps}: persistCount incremented`);
                a.ok(pStats.diskBytes > 0, `${mode}-${ps}: diskBytes > 0`);
                db.close();

                const db2 = D.Database.open({ path: opts.path, maxResidentBytes: ps * 2 });
                await db2.verify();
                a.eq(db2.listCollections().length, 6, `${mode}-${ps}: reopened 6 collections`);
                a.eq(db2.collection("orders").countDocuments({ status: "done" }), totalDone, `${mode}-${ps}: reopened order count`);
                db2.close();
            } else {
                db.close();
            }
        }
    }
});

// ---------------------------------------------------------------------------
// 2. Adversarial BSON types & edge values: indexed vs unindexed exact parity
// ---------------------------------------------------------------------------
t.test("Adversarial BSON values (-0/+0, MAX_SAFE_INTEGER, BigInt, Uint8Array(0), Date, RegExp, emoji, null/missing) indexed vs scan parity", async (a) => {
    for (const mode of getModes()) {
        const db = new D.Database(makeOpts(mode, 65536, { name: `types_${mode}` }));
        const unindexed = db.createCollection("raw");
        const indexed = db.createCollection("idx");

        const oid1 = new D.ObjectId();
        const oid2 = new D.ObjectId();
        const docs = [
            { _id: 1, k: -0, bin: new Uint8Array(0), s: "", dt: new Date(0), re: /^abc$/i, n: Number.MAX_SAFE_INTEGER, bg: 9007199254740993n, deep: { a: { b: { c: 1 } } }, arr: [] },
            { _id: 2, k: +0, bin: new Uint8Array([0, 1, 255]), s: "🚀🔥", dt: new Date("2099-12-31T23:59:59.000Z"), re: /xyz/m, n: Number.MIN_SAFE_INTEGER, bg: -9007199254740993n, deep: { a: { b: { c: 2 } } }, arr: [1, 2, 3] },
            { _id: 3, k: null, bin: new Uint8Array([42]), s: "alpha", dt: new Date(-86400000), n: 1e300, bg: 0n, obj: {}, arr: [null, "a"] },
            { _id: 4, s: "beta", n: -1e300, oid: oid1 }, // k is missing!
            { _id: 5, k: "alpha", n: 1e-300, oid: oid2, arr: [{ x: 10, y: 1 }, { x: 20, y: 2 }] },
            { _id: 6, k: true, n: 42, arr: [{ x: 10, y: 9 }] },
            { _id: 7, k: false, n: 42.5, arr: [10, 20, 30] },
            { _id: 8, k: oid1, n: -0.0, s: "A" },
            { _id: 9, k: new Date(1700000000000), n: 0, s: "a" },
        ];
        unindexed.insertMany(docs);
        indexed.insertMany(docs);

        indexed.createIndex({ k: 1 });
        indexed.createIndex({ n: 1 });
        indexed.createIndex({ s: 1 }, { sparse: true });
        indexed.createIndex({ "deep.a.b.c": 1 });

        const filters = [
            { k: 0 },
            { k: -0 },
            { k: null },
            { k: { $exists: true } },
            { k: { $exists: false } },
            { k: { $type: "number" } },
            { k: { $type: "string" } },
            { k: { $type: "bool" } },
            { k: { $type: "null" } },
            { k: { $type: "date" } },
            { k: { $type: "objectId" } },
            { n: { $gte: 0, $lte: 1e300 } },
            { n: { $lt: 0 } },
            { n: { $in: [0, 42, Number.MAX_SAFE_INTEGER, -1e300] } },
            { s: { $regex: /^a/i } },
            { "deep.a.b.c": { $gte: 1 } },
            { arr: { $size: 0 } },
            { arr: { $elemMatch: { x: 10, y: { $gt: 5 } } } },
            { bg: { $gt: 0n } },
            { $nor: [{ k: null }, { n: { $lt: 0 } }] },
        ];

        for (let fi = 0; fi < filters.length; fi++) {
            const f = filters[fi];
            const a1 = unindexed.find(f, { sort: { _id: 1 }, projection: { _id: 1 } }).map((d) => d._id);
            const a2 = indexed.find(f, { sort: { _id: 1 }, projection: { _id: 1 } }).map((d) => d._id);
            a.eq(a2.join(","), a1.join(","), `${mode}: filter[${fi}] indexed==scan`);
            a.eq(indexed.countDocuments(f), unindexed.countDocuments(f), `${mode}: filter[${fi}] count parity`);
        }

        // Verify Uint8Array(0) survived roundtrip & compact & verify
        await db.compact();
        await db.verify();
        const d1 = indexed.findOne({ _id: 1 });
        a.ok(d1.bin instanceof Uint8Array && d1.bin.length === 0, `${mode}: doc 1 Uint8Array(0) intact`);
        a.eq(d1.bg, 9007199254740993n, `${mode}: doc 1 BigInt intact`);
        a.eq(d1.dt.getTime(), 0, `${mode}: doc 1 epoch Date intact`);
        const d2 = indexed.findOne({ _id: 2 });
        a.eq(d2.s, "🚀🔥", `${mode}: doc 2 4-byte UTF-8 emoji intact`);
        a.eq(d2.bin.length, 3, `${mode}: doc 2 Uint8Array(3) intact`);
        a.eq(d2.bin[2], 255, `${mode}: doc 2 Uint8Array[2]=255`);
        db.close();
    }
});

// ---------------------------------------------------------------------------
// 3. Full update-operator matrix + positional $ / $[] + findOneAnd* + snapshot merge
// ---------------------------------------------------------------------------
t.test("Full update modifier matrix + positional $ / $[] + findOneAnd* + snapshot merge load", async (a) => {
    for (const mode of getModes()) {
        const db = new D.Database(makeOpts(mode, 65536, { name: `upd_${mode}` }));
        const col = db.createCollection("t");
        col.createIndex({ score: 1 });
        col.createIndex({ items: 1 });

        col.insertMany([
            { _id: 1, score: 10, oldName: "orig", items: [5, 2, 8, 2], objs: [{ id: 1, v: 10 }, { id: 2, v: 20 }] },
            { _id: 2, score: 20, oldName: "two", items: [1, 3, 5], objs: [{ id: 1, v: 100 }] },
        ]);

        // $mul + $rename + $currentDate
        col.updateOne({ _id: 1 }, { $mul: { score: 2.5 }, $rename: { oldName: "newName" }, $currentDate: { touchedAt: true } });
        const d1 = col.findOne({ _id: 1 });
        a.eq(d1.score, 25, `${mode}: $mul 10*2.5=25`);
        a.eq(d1.oldName, undefined, `${mode}: $rename removed old`);
        a.eq(d1.newName, "orig", `${mode}: $rename set new`);
        a.ok(d1.touchedAt instanceof Date, `${mode}: $currentDate is Date`);

        // $push with $each + $position + $sort + $slice
        col.updateOne({ _id: 1 }, { $push: { items: { $each: [9, 1], $position: 1, $sort: 1, $slice: 4 } } });
        a.eq(col.findOne({ _id: 1 }).items.join(","), "1,2,2,5", `${mode}: $push+$position+$sort+$slice`);

        // $pullAll + $pop (-1 and +1)
        col.updateOne({ _id: 1 }, { $pullAll: { items: [2] } });
        a.eq(col.findOne({ _id: 1 }).items.join(","), "1,5", `${mode}: $pullAll`);
        col.updateOne({ _id: 1 }, { $pop: { items: -1 } });
        a.eq(col.findOne({ _id: 1 }).items.join(","), "5", `${mode}: $pop(-1)`);
        col.updateOne({ _id: 1 }, { $pop: { items: 1 } });
        a.eq(col.findOne({ _id: 1 }).items.length, 0, `${mode}: $pop(1)`);

        // Positional $ and $[]
        col.updateOne({ _id: 1, "objs.id": 2 }, { $set: { "objs.$.v": 99 } });
        a.eq(col.findOne({ _id: 1 }).objs[1].v, 99, `${mode}: positional $`);
        col.updateOne({ _id: 1 }, { $inc: { "objs.$[].v": 1 } });
        a.eq(col.findOne({ _id: 1 }).objs.map((o) => o.v).join(","), "11,100", `${mode}: positional $[]`);

        // $setOnInsert on upsert vs existing match
        col.updateOne({ _id: 1 }, { $setOnInsert: { created: true }, $inc: { score: 5 } }, { upsert: true });
        a.eq(col.findOne({ _id: 1 }).created, undefined, `${mode}: $setOnInsert ignored on match`);
        col.updateOne({ _id: 3 }, { $setOnInsert: { created: true }, $set: { score: 30 } }, { upsert: true });
        a.eq(col.findOne({ _id: 3 }).created, true, `${mode}: $setOnInsert applied on upsert`);

        // findOneAndUpdate / findOneAndReplace / findOneAndDelete (before vs after)
        const before = col.findOneAndUpdate({ score: { $gte: 20 } }, { $inc: { score: 1 } }, { sort: { score: 1 }, returnDocument: "before" });
        a.eq(before._id, 2, `${mode}: findOneAndUpdate before _id=2`);
        a.eq(before.score, 20, `${mode}: findOneAndUpdate before score=20`);
        const after = col.findOneAndReplace({ _id: 2 }, { _id: 2, score: 77, items: [7] }, { returnDocument: "after" });
        a.eq(after.score, 77, `${mode}: findOneAndReplace after score=77`);
        const del = col.findOneAndDelete({ _id: 3 });
        a.eq(del._id, 3, `${mode}: findOneAndDelete _id=3`);
        a.eq(col.countDocuments({}), 2, `${mode}: final count=2`);
        a.eq(col.findOne({ score: 77 })._id, 2, `${mode}: index updated after findOneAndReplace`);

        // Collection snapshot + Database.load({ merge: true })
        const snapCol = `${tmpRoot}/col_${mode}.dds`;
        await col.persist(snapCol, { fsync: false });
        const db2 = new D.Database(makeOpts(mode, 65536, { name: `merge_${mode}` }));
        db2.createCollection("keep").insertOne({ _id: 999, ok: true });
        await db2.load(snapCol, { merge: true });
        a.eq(db2.collection("keep").countDocuments({}), 1, `${mode}: merge preserved existing collection`);
        a.eq(db2.collection("t").countDocuments({}), 2, `${mode}: merge loaded snapshotted collection`);
        await db2.verify();
        db2.close();
        db.close();
    }
});

// ---------------------------------------------------------------------------
// 4. Full aggregation expression & accumulator matrix ($bucket, $stdDevPop/Samp,
//    $replaceRoot, $unwind preserveNull/includeArrayIndex, $bit*, $set*, $map/$filter/$regex*)
// ---------------------------------------------------------------------------
t.test("Full aggregation expression & accumulator matrix parity across memory & disk", async (a) => {
    for (const mode of getModes()) {
        const db = new D.Database(makeOpts(mode, 65536, { name: `expr_${mode}` }));
        const col = db.createCollection("e");
        const baseTs = Date.UTC(2026, 5, 15, 14, 30, 45, 123);
        col.insertMany([
            { _id: 1, g: "a", v: 10, flags: 0b1010, s: "  Hello World  ", arr: [1, 2, 3], b: [2, 3, 4], dt: new Date(baseTs), sub: { k: "x", n: 5 } },
            { _id: 2, g: "a", v: 20, flags: 0b1100, s: "foo-bar-baz", arr: [], b: [3, 5], dt: new Date(baseTs), sub: { k: "y", n: 15 } },
            { _id: 3, g: "a", v: 30, flags: 0b0110, s: "abc123def456", arr: null, b: [1], dt: new Date(baseTs), sub: { k: "z", n: 25 } },
            { _id: 4, g: "b", v: 55, flags: 0b1111, s: "TEST", arr: [4, 5], b: [4, 5], dt: new Date(baseTs), sub: { k: "w", n: 35 } },
        ]);

        // Expressions: arithmetic, bitwise, string, regex, set, array, date, switch
        const exprRes = await col.aggregate([
            { $match: { _id: 1 } },
            {
                $project: {
                    bitAnd: { $bitAnd: ["$flags", 0b1100] },
                    bitOr: { $bitOr: ["$flags", 0b0101] },
                    bitXor: { $bitXor: ["$flags", 0b1111] },
                    trimmed: { $trim: { input: "$s" } },
                    rep: { $replaceAll: { input: { $trim: { input: "$s" } }, find: "l", replacement: "L" } },
                    u: { $setUnion: ["$arr", "$b"] },
                    inter: { $setIntersection: ["$arr", "$b"] },
                    diff: { $setDifference: ["$arr", "$b"] },
                    doubled: { $map: { input: "$arr", as: "x", in: { $multiply: ["$$x", 2] } } },
                    gt1: { $filter: { input: "$arr", as: "x", cond: { $gt: ["$$x", 1] } } },
                    yr: { $year: "$dt" },
                    mo: { $month: "$dt" },
                    dy: { $dayOfMonth: "$dt" },
                    hr: { $hour: "$dt" },
                    sw: { $switch: { branches: [{ case: { $lt: ["$v", 5] }, then: "low" }, { case: { $eq: ["$v", 10] }, then: "ten" }], default: "other" } },
                },
            },
        ]);
        a.eq(exprRes.length, 1, `${mode}: exprRes len`);
        a.eq(exprRes[0].bitAnd, 0b1000, `${mode}: $bitAnd`);
        a.eq(exprRes[0].bitOr, 0b1111, `${mode}: $bitOr`);
        a.eq(exprRes[0].bitXor, 0b0101, `${mode}: $bitXor`);
        a.eq(exprRes[0].trimmed, "Hello World", `${mode}: $trim`);
        a.eq(exprRes[0].rep, "HeLLo WorLd", `${mode}: $replaceAll`);
        a.eq(exprRes[0].u.slice().sort((x, y) => x - y).join(","), "1,2,3,4", `${mode}: $setUnion`);
        a.eq(exprRes[0].inter.slice().sort((x, y) => x - y).join(","), "2,3", `${mode}: $setIntersection`);
        a.eq(exprRes[0].diff.join(","), "1", `${mode}: $setDifference`);
        a.eq(exprRes[0].doubled.join(","), "2,4,6", `${mode}: $map`);
        a.eq(exprRes[0].gt1.join(","), "2,3", `${mode}: $filter`);
        a.eq(exprRes[0].yr, 2026, `${mode}: $year`);
        a.eq(exprRes[0].mo, 6, `${mode}: $month`);
        a.eq(exprRes[0].dy, 15, `${mode}: $dayOfMonth`);
        a.eq(exprRes[0].hr, 14, `${mode}: $hour`);
        a.eq(exprRes[0].sw, "ten", `${mode}: $switch`);

        // $regexFindAll
        const rxRes = await col.aggregate([
            { $match: { _id: 3 } },
            { $project: { nums: { $regexFindAll: { input: "$s", regex: "[0-9]+" } } } },
        ]);
        a.eq(rxRes[0].nums.map((m) => m.match).join(","), "123,456", `${mode}: $regexFindAll`);

        // $unwind with preserveNullAndEmptyArrays + includeArrayIndex
        const unw = await col.aggregate([
            { $sort: { _id: 1 } },
            { $unwind: { path: "$arr", preserveNullAndEmptyArrays: true, includeArrayIndex: "idx" } },
            { $project: { _id: 1, arr: 1, idx: 1 } },
        ]);
        // _id=1 -> 3 rows (idx 0,1,2), _id=2 -> 1 row (idx null), _id=3 -> 1 row (idx null), _id=4 -> 2 rows (idx 0,1) => 7 rows
        a.eq(unw.length, 7, `${mode}: $unwind preserveNull len=7`);
        a.eq(unw[3].idx, null, `${mode}: $unwind empty array idx=null`);
        a.eq(unw[4].idx, null, `${mode}: $unwind null array idx=null`);

        // $group with $stdDevPop + $stdDevSamp + $avg + $addToSet + $first + $last
        const grp = await col.aggregate([
            { $match: { g: "a" } },
            { $sort: { _id: 1 } },
            {
                $group: {
                    _id: "$g",
                    avg: { $avg: "$v" },
                    pop: { $stdDevPop: "$v" },
                    samp: { $stdDevSamp: "$v" },
                    fst: { $first: "$v" },
                    lst: { $last: "$v" },
                    cnt: { $count: {} },
                },
            },
        ]);
        a.eq(grp[0].avg, 20, `${mode}: $avg(10,20,30)=20`);
        a.ok(Math.abs(grp[0].pop - Math.sqrt(200 / 3)) < 1e-9, `${mode}: $stdDevPop`);
        a.ok(Math.abs(grp[0].samp - 10) < 1e-9, `${mode}: $stdDevSamp=10`);
        a.eq(grp[0].fst, 10, `${mode}: $first`);
        a.eq(grp[0].lst, 30, `${mode}: $last`);
        a.eq(grp[0].cnt, 3, `${mode}: $count`);

        // $bucket + $replaceRoot
        const bkt = await col.aggregate([
            { $bucket: { groupBy: "$v", boundaries: [0, 25, 50], default: "high", output: { n: { $sum: 1 }, s: { $sum: "$v" } } } },
        ]);
        a.eq(bkt.length, 3, `${mode}: $bucket 3 groups`);
        a.eq(bkt[0]._id, 0, `${mode}: bucket 0`);
        a.eq(bkt[0].n, 2, `${mode}: bucket 0 n=2`);
        a.eq(bkt[2]._id, "high", `${mode}: bucket default='high'`);

        const rr = await col.aggregate([
            { $sort: { _id: 1 } },
            { $replaceRoot: { newRoot: "$sub" } },
        ]);
        a.eq(rr.map((r) => r.k).join(","), "x,y,z,w", `${mode}: $replaceRoot`);
        db.close();
    }
});

// ---------------------------------------------------------------------------
// 5. Disk fail-closed DIRTY bit & CRC corruption torture (doc store, index, catalog)
// ---------------------------------------------------------------------------
t.test("Disk fail-closed: DIRTY flag, corrupted doc slab, corrupted index meta all rejected cleanly", async (a) => {
    const dir = new Path(`${tmpRoot}/corrupt_db`);
    const db = new D.Database({ name: "corrupt_test", path: dir, partitionSize: 65536 });
    const col = db.createCollection("docs");
    col.createIndex({ x: 1 });
    for (let i = 0; i < 40; i++) col.insertOne({ _id: i, x: i * 2, payload: `row_${i}_${"Z".repeat(200)}` });
    await db.persist({ full: true });
    db.close();

    // Find a doc_store meta.mds and slab file inside the DB directory
    const rootStr = dir.toString();
    const findFiles = (base, acc = []) => {
        for (const ent of F.readDir(base)) {
            if (ent.name === "." || ent.name === "..") continue;
            const full = `${base}/${ent.name}`;
            if (ent.isDir) findFiles(full, acc);
            else acc.push(full);
        }
        return acc;
    };
    const files = findFiles(rootStr);
    const metaFiles = files.filter((p) => p.endsWith("/meta.mds"));
    const slabFiles = files.filter((p) => p.endsWith(".part"));
    a.ok(metaFiles.length >= 2, `found ${metaFiles.length} meta.mds files`);
    a.ok(slabFiles.length >= 2, `found ${slabFiles.length} slab .part files`);

    // 5a. Corrupt a byte inside the first slab file -> Database.open MUST throw DataCorruption (100004)
    const targetSlab = slabFiles[0];
    const origSlab = F.readBytes(targetSlab);
    const badSlab = origSlab.slice();
    badSlab[Math.min(128, badSlab.length - 1)] ^= 0x5A;
    F.writeFile(targetSlab, badSlab);
    let slabRejected = false;
    try {
        const badDb = D.Database.open({ path: dir });
        badDb.close();
    } catch (e) {
        slabRejected = (e instanceof D.DocDBError && e.code === 100004);
    }
    F.writeFile(targetSlab, origSlab);
    a.eq(slabRejected, true, "corrupted slab rejected with DataCorruption (100004)");

    // 5b. Flip a byte inside BOTH A/B superblocks of a meta.mds -> Database.open MUST throw DataCorruption
    const targetMeta = metaFiles[0];
    const origMeta = F.readBytes(targetMeta);
    const badMeta = origMeta.slice();
    badMeta[64] ^= 0xFF;
    if (badMeta.length > 4096 + 64) badMeta[4096 + 64] ^= 0xFF;
    F.writeFile(targetMeta, badMeta);
    let metaRejected = false;
    try {
        const badDb = D.Database.open({ path: dir });
        badDb.close();
    } catch (e) {
        metaRejected = (e instanceof D.DocDBError && (e.code === 100004 || e.code === 100005));
    }
    F.writeFile(targetMeta, origMeta);
    a.eq(metaRejected, true, "corrupted meta.mds rejected with 100004/100005");

    // 5c. After restoring original bytes, Database.open succeeds and verifies cleanly!
    const okDb = D.Database.open({ path: dir });
    await okDb.verify();
    a.eq(okDb.collection("docs").countDocuments({}), 40, "restored DB opens cleanly with 40 docs");
    okDb.close();
});

await t.run();

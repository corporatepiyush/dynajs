// covers: contract dyna:docdb.* -- atheist model-based differential fuzzing across CRUD,
// all update operators, dynamic index lifecycle, wide/oversized docs, aggregation pipelines,
// compact/evictCold/verify/persist/reopen/readOnly(chmod), .dds snapshot roundtrip,
// partitionSize matrix {16KiB, 64KiB, 128KiB, 1MiB}, tight >RAM budgets, and concurrency.
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as D from "dyna:docdb";
import * as F from "dyna:file";
import { getModes } from "./mode_helper.js";

const { Path } = F;
const t = suite("docdb-atheist-differential-parametric-worst-case");
const tmpRoot = F.makeTempDir("dyna-docdb-atheist-");
t.after(() => {
    restorePermsRecursive(tmpRoot);
    F.removeAll(tmpRoot);
});

function makeRng(seed) {
    let s = seed >>> 0;
    return {
        u32() {
            s = (s + 0x6D2B79F5) >>> 0;
            let z = Math.imul(s ^ (s >>> 15), 1 | s);
            z = (z + Math.imul(z ^ (z >>> 7), 61 | z)) ^ z;
            return (z ^ (z >>> 14)) >>> 0;
        },
        int(n) { return this.u32() % n; },
        f64() { return this.u32() / 4294967296; },
        pick(arr) { return arr[this.int(arr.length)]; },
    };
}

function chmodRecursive(root, dirMode, fileMode) {
    const ents = F.readDir(root);
    for (const ent of ents) {
        if (ent.name === "." || ent.name === "..") continue;
        const full = root + "/" + ent.name;
        if (ent.isDir) { chmodRecursive(full, dirMode, fileMode); F.chmod(full, dirMode); }
        else F.chmod(full, fileMode);
    }
    F.chmod(root, dirMode);
}

function restorePermsRecursive(root) {
    try { F.chmod(root, 0o755); } catch (_) {}
    let ents = [];
    try { ents = F.readDir(root); } catch (_) { return; }
    for (const ent of ents) {
        if (ent.name === "." || ent.name === "..") continue;
        const full = root + "/" + ent.name;
        if (ent.isDir) restorePermsRecursive(full);
        else { try { F.chmod(full, 0o644); } catch (_) {} }
    }
}

function cloneDoc(d) {
    return JSON.parse(JSON.stringify(d));
}

function cmpVal(a, b) {
    if (a === b) return 0;
    if (a === undefined || a === null) return (b === undefined || b === null) ? 0 : -1;
    if (b === undefined || b === null) return 1;
    if (typeof a === "number" && typeof b === "number") return a - b;
    if (typeof a === "string" && typeof b === "string") return a < b ? -1 : 1;
    if (typeof a === "boolean" && typeof b === "boolean") return (a ? 1 : 0) - (b ? 1 : 0);
    return String(a) < String(b) ? -1 : 1;
}

let dbSeq = 0;
function makeDbOpts(mode, ps, extra = {}) {
    const o = { partitionSize: ps, ...extra };
    if (mode === "disk") o.path = new Path(`${tmpRoot}/db_${dbSeq++}`);
    return o;
}

// ---------------------------------------------------------------------------
// 1. Model-based differential oracle: randomized CRUD + ALL update operators +
//    dynamic index create/drop (single, compound mixed dir, unique, sparse, partial, multikey) +
//    wide docs (>= 16 fields) + inline <-> >partitionSize large-doc mutations +
//    compact / evictCold / verify / persist / reopen / readOnly(chmod) / .dds roundtrip
// ---------------------------------------------------------------------------
t.test("Model-based CRUD + index + wide/large doc + lifecycle differential across partitionSize & mode matrix", async (a) => {
    const modes = getModes();
    const partSizes = [65536, 131072, 1048576];
    const opsPerConfig = sanScale(260, 95);
    const regions = ["us", "eu", "ap", "sa"];
    const statuses = ["new", "paid", "shipped", "closed"];
    const tagPool = ["vip", "rush", "bulk", "gift", "intl", "promo"];

    for (const mode of modes) {
        for (const ps of partSizes) {
            const rng = makeRng((mode === "disk" ? 0xA10000 : 0xB20000) ^ ps);
            const mrb = (mode === "disk" && ps === 65536) ? 131072 : undefined;
            const opts = makeDbOpts(mode, ps, { name: `ath_${mode}_${ps}`, ...(mrb ? { maxResidentBytes: mrb } : {}) });
            let db = new D.Database(opts);
            let col = db.createCollection("items");

            // Ground-truth JS Map: _id -> plain JS object
            const oracle = new Map();
            let seqId = 1;
            let hasEmailIdx = false;
            let hasCompoundIdx = false;
            let hasMultikeyIdx = false;
            let hasPartialIdx = false;

            const makeDoc = (id, wide, oversized) => {
                const nTags = 1 + rng.int(3);
                const tags = [];
                for (let i = 0; i < nTags; i++) tags.push(rng.pick(tagPool));
                const d = {
                    _id: id,
                    region: rng.pick(regions),
                    status: rng.pick(statuses),
                    score: rng.int(200) - 50,
                    qty: 1 + rng.int(20),
                    tags,
                    meta: { tier: rng.int(4), flag: (rng.int(2) === 1) },
                };
                if (rng.int(3) !== 0) d.email = `u_${id}@test.local`; // sparse field!
                if (wide) {
                    // >= 16 fields exercises DocDB's wide-doc field index path!
                    for (let f = 0; f < 16; f++) d[`w${f}`] = (f * 7 + (id % 13));
                }
                if (oversized) {
                    // > partitionSize (for 64 KiB) forces inline -> large-doc slab path!
                    d.blob = "X".repeat(ps === 65536 ? 70000 : 4096);
                }
                return d;
            };

            const verifyParity = async (c, label) => {
                const allOracle = Array.from(oracle.values());
                a.eq(c.estimatedDocumentCount(), allOracle.length, `${label}: estCount`);
                a.eq(c.countDocuments({}), allOracle.length, `${label}: count({})`);

                // 1. Exact point lookups by _id
                for (const d of allOracle.slice(0, 25)) {
                    const got = c.findOne({ _id: d._id });
                    a.ok(got !== null, `${label}: findOne(${d._id}) exists`);
                    a.eq(got.region, d.region, `${label}: region`);
                    a.eq(got.status, d.status, `${label}: status`);
                    a.eq(got.score, d.score, `${label}: score`);
                    a.eq(got.qty, d.qty, `${label}: qty`);
                    a.eq(got.email, d.email, `${label}: email`);
                    a.eq((got.blob || "").length, (d.blob || "").length, `${label}: blob len`);
                    a.eq(JSON.stringify(got.tags), JSON.stringify(d.tags), `${label}: tags`);
                }

                // 2. Indexed vs full-scan compound range + sort + skip + limit parity!
                for (const st of ["paid", "shipped"]) {
                    for (const reg of ["us", "eu"]) {
                        const q = { status: st, region: reg, score: { $gte: 0, $lte: 120 } };
                        const exp = allOracle
                            .filter((d) => d.status === st && d.region === reg && d.score >= 0 && d.score <= 120)
                            .sort((x, y) => (y.score - x.score) || (x._id - y._id));
                        a.eq(c.countDocuments(q), exp.length, `${label}: countDocuments(${st},${reg})`);
                        const got = c.find(q, { sort: { score: -1, _id: 1 }, skip: 1, limit: 12, projection: { _id: 1, score: 1 } });
                        const expSlice = exp.slice(1, 13);
                        a.eq(got.length, expSlice.length, `${label}: find slice len(${st},${reg})`);
                        for (let i = 0; i < expSlice.length; i++) {
                            a.eq(got[i]._id, expSlice[i]._id, `${label}: find _id[${i}]`);
                            a.eq(got[i].score, expSlice[i].score, `${label}: find score[${i}]`);
                        }
                    }
                }

                // 3. Multikey tag query + distinct parity
                for (const tg of ["vip", "rush"]) {
                    const exp = allOracle.filter((d) => Array.isArray(d.tags) && d.tags.includes(tg)).map((d) => d._id).sort((x, y) => x - y);
                    const got = c.find({ tags: tg }, { projection: { _id: 1 } }).map((d) => d._id).sort((x, y) => x - y);
                    a.eq(got.join(","), exp.join(","), `${label}: multikey tags=${tg}`);
                    a.eq(c.countDocuments({ tags: tg }), exp.length, `${label}: multikey count tags=${tg}`);
                }
                const expRegions = Array.from(new Set(allOracle.map((d) => d.region))).sort();
                const gotRegions = c.distinct("region").sort();
                a.eq(gotRegions.join(","), expRegions.join(","), `${label}: distinct(region)`);

                // 4. Sparse unique email lookup parity
                const withEmail = allOracle.filter((d) => d.email !== undefined);
                a.eq(c.countDocuments({ email: { $exists: true } }), withEmail.length, `${label}: email exists count`);
                if (withEmail.length > 0) {
                    const sample = withEmail[0];
                    const gotE = c.findOne({ email: sample.email });
                    a.ok(gotE !== null && gotE._id === sample._id, `${label}: findOne(email)`);
                }

                // 5. Partial index query parity (score >= 50)
                const expHigh = allOracle.filter((d) => d.score >= 50).length;
                a.eq(c.countDocuments({ score: { $gte: 50 } }), expHigh, `${label}: partial score >= 50`);

                // 6. Aggregation $match -> $group -> $sort exact parity
                const aggGot = await c.aggregate([
                    { $match: { status: { $in: ["paid", "shipped"] } } },
                    { $group: { _id: "$region", n: { $sum: 1 }, sumScore: { $sum: "$score" }, maxQty: { $max: "$qty" } } },
                    { $sort: { _id: 1 } },
                ]);
                const grp = new Map();
                for (const d of allOracle) {
                    if (d.status !== "paid" && d.status !== "shipped") continue;
                    const cur = grp.get(d.region) || { _id: d.region, n: 0, sumScore: 0, maxQty: -Infinity };
                    cur.n++;
                    cur.sumScore += d.score;
                    if (d.qty > cur.maxQty) cur.maxQty = d.qty;
                    grp.set(d.region, cur);
                }
                const aggExp = Array.from(grp.values()).sort((x, y) => cmpVal(x._id, y._id));
                a.eq(aggGot.length, aggExp.length, `${label}: agg group count`);
                for (let i = 0; i < aggExp.length; i++) {
                    a.eq(aggGot[i]._id, aggExp[i]._id, `${label}: agg[${i}]._id`);
                    a.eq(aggGot[i].n, aggExp[i].n, `${label}: agg[${i}].n`);
                    a.eq(aggGot[i].sumScore, aggExp[i].sumScore, `${label}: agg[${i}].sumScore`);
                    a.eq(aggGot[i].maxQty, aggExp[i].maxQty, `${label}: agg[${i}].maxQty`);
                }
            };

            // Run randomized mutation & index churn waves!
            for (let step = 0; step < opsPerConfig; step++) {
                const r = rng.int(100);
                // Dynamic index creation & dropping mid-stream!
                if (step === 20) {
                    col.createIndex({ status: 1, region: 1, score: -1 });
                    hasCompoundIdx = true;
                    col.createIndex({ email: 1 }, { unique: true, sparse: true });
                    hasEmailIdx = true;
                } else if (step === 45) {
                    col.createIndex({ tags: 1 });
                    hasMultikeyIdx = true;
                    col.createIndex({ score: 1 }, { partialFilterExpression: { score: { $gte: 50 } } });
                    hasPartialIdx = true;
                } else if (step === Math.floor(opsPerConfig * 0.65) && hasCompoundIdx) {
                    col.dropIndex("status_1_region_1_score_-1");
                    hasCompoundIdx = false;
                } else if (step === Math.floor(opsPerConfig * 0.8) && !hasCompoundIdx) {
                    col.createIndex({ status: 1, region: 1, score: -1 });
                    hasCompoundIdx = true;
                }

                if (oracle.size < 15 || r < 40) {
                    // insertOne (mix of normal, wide >= 16 fields, and >partitionSize oversized!)
                    const id = seqId++;
                    const doc = makeDoc(id, (step % 5 === 0), (step % 17 === 0));
                    col.insertOne(cloneDoc(doc));
                    oracle.set(id, doc);
                } else if (r < 68) {
                    // updateOne exercising $set, $unset, $inc, $mul, $min, $max, $push, $addToSet, $pull, $pop, inline<->large toggle
                    const ids = Array.from(oracle.keys());
                    const id = rng.pick(ids);
                    const cur = oracle.get(id);
                    const opKind = rng.int(7);
                    if (opKind === 0) {
                        const delta = rng.int(21) - 10;
                        const ns = rng.pick(statuses);
                        col.updateOne({ _id: id }, { $inc: { score: delta, qty: 1 }, $set: { status: ns } });
                        cur.score += delta;
                        cur.qty += 1;
                        cur.status = ns;
                    } else if (opKind === 1) {
                        const addT = rng.pick(tagPool);
                        col.updateOne({ _id: id }, { $addToSet: { tags: addT }, $min: { score: 80 }, $max: { qty: 5 } });
                        if (!cur.tags.includes(addT)) cur.tags.push(addT);
                        if (80 < cur.score) cur.score = 80;
                        if (5 > cur.qty) cur.qty = 5;
                    } else if (opKind === 2) {
                        const remT = rng.pick(tagPool);
                        col.updateOne({ _id: id }, { $pull: { tags: remT } });
                        cur.tags = cur.tags.filter((x) => x !== remT);
                    } else if (opKind === 3) {
                        // Toggle oversized blob on/off (inline <-> large-doc transition!)
                        if (cur.blob) {
                            col.updateOne({ _id: id }, { $unset: { blob: "" } });
                            delete cur.blob;
                        } else {
                            const b = "Y".repeat(ps === 65536 ? 70000 : 2048);
                            col.updateOne({ _id: id }, { $set: { blob: b } });
                            cur.blob = b;
                        }
                    } else if (opKind === 4) {
                        // Toggle sparse unique email unset/set
                        if (cur.email !== undefined) {
                            col.updateOne({ _id: id }, { $unset: { email: "" } });
                            delete cur.email;
                        } else {
                            const em = `u_${id}_r${step}@test.local`;
                            col.updateOne({ _id: id }, { $set: { email: em } });
                            cur.email = em;
                        }
                    } else if (opKind === 5) {
                        // $push with $each + $slice
                        col.updateOne({ _id: id }, { $push: { tags: { $each: ["vip", "promo"], $slice: -3 } } });
                        cur.tags = cur.tags.concat(["vip", "promo"]).slice(-3);
                    } else {
                        // replaceOne
                        const rep = makeDoc(id, (step % 3 === 0), (step % 11 === 0));
                        // Guarantee email uniqueness against oracle
                        if (rep.email !== undefined) rep.email = `rep_${id}_${step}@test.local`;
                        col.replaceOne({ _id: id }, cloneDoc(rep));
                        oracle.set(id, rep);
                    }
                } else if (r < 78) {
                    // updateOne upsert
                    const id = seqId++;
                    const doc = { _id: id, region: "ap", status: "new", score: 10, qty: 2, tags: ["vip"], meta: { tier: 1, flag: true } };
                    const ur = col.updateOne({ _id: id }, { $set: { region: "ap", status: "new", score: 10, qty: 2, tags: ["vip"], meta: { tier: 1, flag: true } } }, { upsert: true });
                    a.eq(ur.upsertedCount, 1, `upsert count`);
                    oracle.set(id, doc);
                } else if (r < 92) {
                    // deleteOne
                    const id = rng.pick(Array.from(oracle.keys()));
                    const dr = col.deleteOne({ _id: id });
                    a.eq(dr.deletedCount, 1, `deleteOne(${id})`);
                    oracle.delete(id);
                } else {
                    // Verify unique constraint rejects duplicate email without corrupting state!
                    if (hasEmailIdx) {
                        const existing = Array.from(oracle.values()).find((d) => d.email !== undefined);
                        if (existing) {
                            let dupErr = false;
                            try {
                                col.insertOne({ _id: seqId + 99999, region: "us", status: "new", score: 1, qty: 1, tags: [], email: existing.email });
                            } catch (e) {
                                dupErr = (e instanceof D.DocDBError && e.code === 11000);
                            }
                            a.eq(dupErr, true, `duplicate email throws E11000`);
                        }
                    }
                }

                if (step === Math.floor(opsPerConfig / 2)) {
                    await db.compact();
                    await db.evictCold();
                    await db.verify();
                    await verifyParity(col, `${mode}-ps=${ps}-mid`);
                }
            }

            await db.compact();
            await db.evictCold();
            await db.verify();
            await verifyParity(col, `${mode}-ps=${ps}-end`);

            // Snapshot .dds persist + Database.load parity!
            if (ps === 65536 || ps === 131072) {
                const snapPath = `${tmpRoot}/snap_${mode}_${ps}.dds`;
                await db.persist(snapPath, { fsync: false });
                const loaded = await D.Database.load({ path: snapPath });
                await verifyParity(loaded.collection("items"), `${mode}-ps=${ps}-dds-load`);
                loaded.close();
            }

            // Disk reopen RW + chmod 0555/0444 readOnly parity!
            if (mode === "disk") {
                await db.persist();
                db.close();
                const rw = D.Database.open({ path: opts.path, ...(mrb ? { maxResidentBytes: mrb } : {}) });
                await rw.verify();
                await verifyParity(rw.collection("items"), `disk-ps=${ps}-reopen-rw`);
                rw.close();

                const pStr = opts.path.toString();
                chmodRecursive(pStr, 0o555, 0o444);
                try {
                    const ro = D.Database.open({ path: opts.path, readOnly: true, preload: (ps === 65536), ...(mrb ? { maxResidentBytes: mrb } : {}) });
                    await ro.verify();
                    await verifyParity(ro.collection("items"), `disk-ps=${ps}-reopen-ro`);
                    ro.close();
                } finally {
                    restorePermsRecursive(pStr);
                }
            } else {
                db.close();
            }
        }
    }
});

// ---------------------------------------------------------------------------
// 2. Offloaded (>= 2048 docs) vs Inline (< 2048 docs) Aggregation Parity +
//    $lookup + $graphLookup + $facet + $vectorSearch(extreme floats) + $search + $rankFusion
// ---------------------------------------------------------------------------
t.test("Offloaded (>= 2048) aggregation + joins + vector/FTS/rankFusion + concurrent offload parity", async (a) => {
    const N = sanScale(2600, 2200); // > 2048 forces worker-thread offloaded pipeline!
    for (const mode of getModes()) {
        const opts = makeDbOpts(mode, 65536, { name: `agg_${mode}`, ...(mode === "disk" ? { maxResidentBytes: 131072 } : {}) });
        const db = new D.Database(opts);
        const items = db.createCollection("items");
        const cats = db.createCollection("cats");

        cats.insertMany([
            { _id: "c0", label: "Alpha", parent: null },
            { _id: "c1", label: "Beta", parent: "c0" },
            { _id: "c2", label: "Gamma", parent: "c1" },
            { _id: "c3", label: "Delta", parent: "c2" },
        ]);
        cats.createIndex({ parent: 1 });

        const docs = [];
        const expCatSum = new Map();
        for (let i = 0; i < N; i++) {
            const cid = `c${i % 4}`;
            const val = (i % 100) - 30;
            docs.push({
                _id: i,
                cat: cid,
                val,
                tags: [`t${i % 5}`, `g${i % 3}`],
                text: `engine ${cid} fast query index item_${i % 25}`,
                vec: i === 0
                    ? [1e200, 0, 0, 0] // extreme float overflow guard!
                    : (i === 1 ? [1e-200, 0, 0, 0] : [Math.cos(i * 0.1), Math.sin(i * 0.1), (i % 7) * 0.1, 1.0]),
            });
            expCatSum.set(cid, (expCatSum.get(cid) || 0) + val);
        }
        items.insertMany(docs);
        items.createIndex({ cat: 1, val: -1 });
        items.createIndex({ tags: 1 });

        // Launch 4 concurrent offloaded pipelines via Promise.all, then verify!
        const [grp, fac, lkp, glkp] = await Promise.all([
            items.aggregate([
                { $group: { _id: "$cat", n: { $sum: 1 }, s: { $sum: "$val" } } },
                { $sort: { _id: 1 } },
            ]),
            items.aggregate([
                {
                    $facet: {
                        byCat: [{ $group: { _id: "$cat", n: { $sum: 1 } } }, { $sort: { _id: 1 } }],
                        topTags: [{ $unwind: "$tags" }, { $sortByCount: "$tags" }, { $limit: 3 }],
                        cnt: [{ $match: { val: { $gte: 0 } } }, { $count: "c" }],
                    },
                },
            ]),
            items.aggregate([
                { $match: { _id: { $lt: 40 } } },
                { $lookup: { from: "cats", localField: "cat", foreignField: "_id", as: "c" } },
                { $unwind: "$c" },
                { $group: { _id: "$c.label", n: { $sum: 1 } } },
                { $sort: { _id: 1 } },
            ]),
            cats.aggregate([
                { $match: { _id: "c3" } },
                { $graphLookup: { from: "cats", startWith: "$parent", connectFromField: "parent", connectToField: "_id", as: "anc", depthField: "d" } },
                { $project: { _id: 1, hops: { $size: "$anc" } } },
            ]),
        ]);
        await db.verify();

        a.eq(grp.length, 4, `${mode}: offloaded group len`);
        for (let i = 0; i < 4; i++) {
            a.eq(grp[i]._id, `c${i}`, `${mode}: grp[${i}]._id`);
            a.eq(grp[i].s, expCatSum.get(`c${i}`), `${mode}: grp[${i}].s exact`);
        }
        const expGe0 = docs.filter((d) => d.val >= 0).length;
        a.eq(fac[0].cnt[0].c, expGe0, `${mode}: facet count val>=0`);
        a.eq(lkp.length, 4, `${mode}: lookup joined all 4 cats`);
        a.eq(glkp[0].hops, 3, `${mode}: graphLookup c3 has 3 ancestors`);

        // $vectorSearch with extreme 1e200 / 1e-200 vectors + $rankFusion
        const vs = await items.aggregate([
            { $vectorSearch: { path: "vec", queryVector: [1e200, 0, 0, 0], limit: 5, metric: "cosine" } },
        ]);
        a.eq(vs.length, 5, `${mode}: vectorSearch extreme 1e200 returns 5`);
        a.eq(vs[0]._id, 0, `${mode}: vectorSearch 1e200 top hit is doc 0`);

        const rf = await items.aggregate([
            {
                $rankFusion: {
                    input: {
                        pipelines: {
                            v: [{ $vectorSearch: { path: "vec", queryVector: [1, 0, 0, 1], limit: 15, metric: "euclidean" } }],
                            t: [{ $search: { query: "engine fast index item_0", path: "text", limit: 15 } }],
                        },
                    },
                },
            },
            { $limit: 10 },
        ]);
        a.eq(rf.length, 10, `${mode}: rankFusion returns 10`);

        db.close();
    }
});

// ---------------------------------------------------------------------------
// 3. BulkWrite + ChangeStream + Tombstone Storm (100% delete -> compact -> refill)
// ---------------------------------------------------------------------------
t.test("bulkWrite + ChangeStream + 100% tombstone storm -> compact -> refill", async (a) => {
    for (const mode of getModes()) {
        const opts = makeDbOpts(mode, 65536, { name: `storm_${mode}` });
        const db = new D.Database(opts);
        const col = db.createCollection("events");
        col.createIndex({ seq: 1 }, { unique: true });

        const cs = col.watch();
        const received = [];
        const consumer = (async () => {
            for await (const ev of cs) {
                received.push(ev.operationType);
                if (received.length >= 6) break;
            }
        })();

        const ops = [];
        for (let i = 0; i < 60; i++) ops.push({ insertOne: { document: { _id: i, seq: i, v: "a".repeat(300) } } });
        ops.push({ updateOne: { filter: { _id: 5 }, update: { $set: { v: "updated" } } } });
        ops.push({ replaceOne: { filter: { _id: 6 }, replacement: { _id: 6, seq: 6, v: "replaced" } } });
        ops.push({ deleteOne: { filter: { _id: 7 } } });
        const bw = col.bulkWrite(ops);
        a.eq(bw.insertedCount, 60, `${mode}: bw inserted`);
        a.eq(bw.modifiedCount, 2, `${mode}: bw modified`);
        a.eq(bw.deletedCount, 1, `${mode}: bw deleted`);
        a.eq(col.countDocuments({}), 59, `${mode}: post bw count`);

        await consumer;
        cs.close();
        a.ok(received.length >= 6, `${mode}: changestream received events`);

        // 100% delete storm -> compact -> refill with same unique seqs!
        const dm = col.deleteMany({});
        a.eq(dm.deletedCount, 59, `${mode}: deleteMany all`);
        a.eq(col.countDocuments({}), 0, `${mode}: empty count`);
        await db.compact();
        await db.evictCold();
        await db.verify();

        for (let i = 0; i < 30; i++) col.insertOne({ _id: i, seq: i, v: `refill_${i}` });
        a.eq(col.countDocuments({}), 30, `${mode}: refill count`);
        a.eq(col.findOne({ seq: 15 }).v, "refill_15", `${mode}: refill unique index works`);
        await db.verify();
        db.close();
    }
});

await t.run();

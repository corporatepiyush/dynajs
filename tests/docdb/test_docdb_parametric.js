// covers: contract dyna:docdb.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { Database, Collection, ChangeStream, DocDBError, ObjectId } from "dyna:docdb";
import * as F from "dyna:file";

const t = suite("docdb-parametric");
const tr = createTracker("docdb");
let tmpDir = null;

function ensureTmpDir() {
    if (!tmpDir) tmpDir = F.makeTempDir("dyna-param-docdb-");
    return tmpDir;
}

t.after(() => {
    if (tmpDir) try { F.removeAll(tmpDir); } catch (_) {}
});

t.test("Database, Collection CRUD, query/update operators, bulkWrite, indexes, explain, persist/load", async (a) => {
    const db = new Database({ name: "shop", changeStreamCapacity: 128 });
    a.eq(db.name, "shop");
    a.eq(db.closed, false);

    const oid = new ObjectId();
    a.eq(oid.toHexString().length, 24);
    a.eq(oid.equals(oid.toHexString()), true);
    a.ok(oid.getTimestamp() instanceof Date);

    const users = db.createCollection("users");
    a.eq(users.name, "users");
    a.throws(() => db.createCollection("users"), DocDBError);
    a.deep(db.listCollections(), ["users"]);

    const ins1 = users.insertOne({ name: "Alice", age: 30, tags: ["admin", "dev"], score: 100 });
    a.eq(ins1.acknowledged, true);
    a.ok(ins1.insertedId instanceof ObjectId);

    const insM = users.insertMany([
        { name: "Bob", age: 25, tags: ["dev"], score: 80 },
        { name: "Carol", age: 35, tags: ["ops"], score: 90 },
        { name: "Dave", age: 28, tags: ["dev", "ops"], score: 70 },
    ]);
    a.eq(insM.insertedCount, 3);
    a.eq(users.estimatedDocumentCount(), 4);
    a.eq(users.countDocuments({ age: { $gte: 28 } }), 3);
    a.deep(users.distinct("tags").sort(), ["admin", "dev", "ops"]);

    const idxName = users.createIndex({ age: 1 }, { name: "age_asc" });
    a.eq(idxName, "age_asc");
    a.eq(users.listIndexes().length, 2);

    const found = users.find({ $and: [{ age: { $gte: 25, $lte: 35 } }, { tags: { $in: ["dev"] } }] }, { sort: { age: 1 }, projection: { name: 1, age: 1, _id: 0 } });
    a.deep(found, [{ name: "Bob", age: 25 }, { name: "Dave", age: 28 }, { name: "Alice", age: 30 }]);
    a.eq(users.findOne({ name: /^Al/ }).name, "Alice");

    const exp = users.explain({ age: { $gte: 28 } });
    a.ok(exp.queryPlanner.winningPlan && exp.executionStats.nReturned === 3);

    const u1 = users.updateOne({ name: "Bob" }, { $inc: { score: 5 }, $addToSet: { tags: "lead" }, $set: { active: true } });
    a.eq(u1.matchedCount, 1);
    a.eq(u1.modifiedCount, 1);
    const uM = users.updateMany({ tags: "ops" }, { $push: { tags: "oncall" } });
    a.eq(uM.modifiedCount, 2);

    const fUpd = users.findOneAndUpdate({ name: "Carol" }, { $set: { score: 95 } }, { returnDocument: "after" });
    a.eq(fUpd.score, 95);
    const fRep = users.findOneAndReplace({ name: "Dave" }, { name: "Dave2", age: 29, tags: ["dev"], score: 75 }, { returnDocument: "after" });
    a.eq(fRep.name, "Dave2");
    const rep1 = users.replaceOne({ name: "Dave2" }, { name: "Dave3", age: 29, tags: ["dev"], score: 76 });
    a.eq(rep1.modifiedCount, 1);

    const bw = users.bulkWrite([
        { insertOne: { document: { name: "Eve", age: 22, tags: ["intern"], score: 60 } } },
        { updateOne: { filter: { name: "Eve" }, update: { $inc: { score: 10 } } } },
        { deleteOne: { filter: { name: "Eve" } } },
    ]);
    a.eq(bw.insertedCount, 1);
    a.eq(bw.modifiedCount, 1);
    a.eq(bw.deletedCount, 1);

    const del1 = users.findOneAndDelete({ name: "Dave3" });
    a.eq(del1.name, "Dave3");
    a.eq(users.deleteOne({ name: "nobody" }).deletedCount, 0);
    a.eq(users.deleteMany({ name: "nobody" }).deletedCount, 0);

    const dir = ensureTmpDir();
    const snapPath = String(dir.join("db.snap"));
    const pRes = await db.persist(snapPath, { fsync: false });
    a.eq(pRes.documents, 3);
    const db2 = await Database.load({ path: snapPath });
    a.eq(db2.name, "shop");
    a.eq(db2.collection("users").countDocuments(), 3);
    const cSnap = String(dir.join("coll.snap"));
    await users.persist(cSnap, { fsync: false });
    await db2.load(cSnap, { merge: true });
    db2.close();

    users.dropIndex("age_asc");
    a.eq(db.stats().documents, 3);
    a.eq(db.dropCollection("users"), true);
    a.eq(users.drop(), false);
    a.throws(() => new Collection(), Error);
    a.throws(() => new ChangeStream(), Error);
    a.ok(new DocDBError("msg", 2).code === 2);
    db.close();
    a.eq(db.closed, true);
    tr.hitN("roundtrip", 34, "docdb.core");
});

t.test("aggregate pipelines ($match/$group/$unwind/$lookup/$graphLookup/$facet/$vectorSearch/$search/$rankFusion) and ChangeStream", async (a) => {
    const db = new Database({ name: "agg" });
    const docs = db.collection("docs");
    const links = db.collection("links");

    const cs = docs.watch([], { fullDocument: "updateLookup" });
    const dbCs = db.watch();
    a.eq(cs.closed, false);

    docs.insertMany([
        { _id: "d1", cat: "ml", text: "fast vector search engine", vec: [1, 0, 0], nums: [1, 2] },
        { _id: "d2", cat: "ml", text: "neural network transformer", vec: [0.8, 0.6, 0], nums: [3] },
        { _id: "d3", cat: "db", text: "vector database index engine", vec: [0, 1, 0], nums: [4, 5] },
    ]);
    links.insertMany([
        { from: "d1", to: "d2" },
        { from: "d2", to: "d3" },
    ]);

    const ev1 = cs.tryNext();
    a.ok(ev1 && ev1.operationType === "insert" && ev1.fullDocument._id === "d1");
    a.ok(cs.resumeToken && typeof cs.resumeToken._data === "string");
    cs.close();
    a.eq(cs.closed, true);
    await dbCs[Symbol.asyncDispose]();

    const gRes = await docs.aggregate([
        { $unwind: "$nums" },
        { $group: { _id: "$cat", total: { $sum: "$nums" }, cnt: { $count: {} } } },
        { $sort: { _id: 1 } },
    ]);
    a.deep(gRes, [{ _id: "db", total: 9, cnt: 2 }, { _id: "ml", total: 6, cnt: 3 }]);

    const lkRes = await docs.aggregate([
        { $match: { _id: "d1" } },
        { $lookup: { from: "links", localField: "_id", foreignField: "from", as: "out" } },
        { $graphLookup: { from: "links", startWith: "$_id", connectFromField: "to", connectToField: "from", as: "reach", maxDepth: 3, depthField: "d" } },
    ]);
    a.eq(lkRes[0].out.length, 1);
    a.eq(lkRes[0].reach.length, 2);

    const fRes = await docs.aggregate([
        { $facet: { byCat: [{ $sortByCount: "$cat" }], total: [{ $count: "n" }] } },
    ]);
    a.eq(fRes[0].total[0].n, 3);

    const vsRes = await docs.aggregate([
        { $vectorSearch: { path: "vec", queryVector: [1, 0, 0], limit: 2, metric: "cosine" } },
    ]);
    a.eq(vsRes.length, 2);
    a.eq(vsRes[0]._id, "d1");

    const sRes = await docs.aggregate([
        { $search: { query: "vector engine", path: "text", limit: 3 } },
    ]);
    a.ok(sRes.length >= 2);

    const rfRes = await docs.aggregate([
        {
            $rankFusion: {
                input: {
                    pipelines: {
                        vec: [{ $vectorSearch: { path: "vec", queryVector: [1, 0, 0], limit: 3 } }],
                        txt: [{ $search: { query: "vector", path: "text", limit: 3 } }],
                    },
                },
                scoreDetails: true,
            },
        },
    ]);
    a.ok(rfRes.length >= 2 && rfRes[0].scoreDetails);
    tr.hitN("edge", 16, "docdb.aggregate");

    const rng = makeRng(5101);
    const items = db.collection("items");
    items.createIndex({ v: 1 });
    const nOps = sanScale(240, 90);
    for (let i = 0; i < nOps; i++) {
        const v = rng.range(-500, 500);
        items.insertOne({ _id: i, v, g: i % 5 });
        const hit = items.findOne({ _id: i });
        a.eq(hit.v, v);
        tr.hitN("random", 2, "docdb.insertFind");
    }
    const cntGt = items.countDocuments({ v: { $gt: 0 } });
    const scanGt = items.find({ v: { $gt: 0 } }).length;
    a.eq(cntGt, scanGt);
    await db[Symbol.asyncDispose]();
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

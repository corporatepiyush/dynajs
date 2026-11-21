// covers: dyna:docdb.Database dyna:docdb.Collection dyna:docdb.ChangeStream
// test_docdb_close_in_getter.js -- user code run inside a method (getters, toString, prototype setters, the RegExp constructor called
// when a stored pattern is decoded) closes the Database or drops the collection: close() is refused, a drop is seen by the method.
import { Database } from "dyna:docdb";
import * as file from "dyna:file";
import { suite } from "../lib/kit.js";
import { trap, onGet, withSetter, withRegExp, refused } from "../lib/inhook.js";

const t = suite("test_docdb_close_in_getter");

const make = (docs = [{ _id: 1, a: 1 }, { _id: 2, a: 2 }]) => {
    const db = new Database("g");
    const c = db.collection("c");
    if (docs.length) c.insertMany(docs);
    return { db, c };
};
const closer = (db) => trap(() => db.close());
const dropper = (db) => trap(() => db.dropCollection("c"));

const CALLS = {
    insertOne: (c, t) => c.insertOne(onGet(t, "z", 1, { _id: 9 })),
    insertMany: (c, t) => c.insertMany([onGet(t, "z", 1, { _id: 9 })]),
    find: (c, t) => c.find(onGet(t, "a", 1)),
    findOne: (c, t) => c.findOne(onGet(t, "a", 1)),
    countDocuments: (c, t) => c.countDocuments(onGet(t, "a", 1)),
    distinct: (c, t) => c.distinct({ toString() { t.run(); return "a"; } }),
    distinctFilter: (c, t) => c.distinct("a", onGet(t, "a", 1)),
    updateOne: (c, t) => c.updateOne({ _id: 1 }, onGet(t, "$set", { a: 7 })),
    updateMany: (c, t) => c.updateMany(onGet(t, "a", 1), { $set: { b: 1 } }),
    replaceOne: (c, t) => c.replaceOne({ _id: 1 }, onGet(t, "a", 5)),
    findOneAndUpdate: (c, t) => c.findOneAndUpdate({ _id: 1 }, onGet(t, "$set", { a: 7 })),
    deleteOne: (c, t) => c.deleteOne(onGet(t, "a", 1)),
    deleteMany: (c, t) => c.deleteMany(onGet(t, "a", 1)),
    findOneAndDelete: (c, t) => c.findOneAndDelete(onGet(t, "a", 1)),
    createIndex: (c, t) => c.createIndex(onGet(t, "a", 1)),
    dropIndex: (c, t) => c.dropIndex(onGet(t, "a", 1)),
    explain: (c, t) => c.explain(onGet(t, "a", 1)),
};

for (const [name, call] of Object.entries(CALLS)) {
    t.test(name + ": close from a getter is refused", (a) => {
        const { db, c } = make();
        const h = closer(db);
        try { call(c, h); } catch (e) { a.ok(/index/.test(e.message), name + " threw " + e.message); }
        refused(a, h);
        a.eq(db.closed, false, "still open");
        db.close();
    });
}

const DROPPED = {
    insertOne: (r, c) => r.insertedId === 9 && c.countDocuments() === 1,
    find: (r) => r.length === 0,
    findOne: (r) => r === null,
    countDocuments: (r) => r === 0,
    distinct: (r) => r.length === 0,
    distinctFilter: (r) => r.length === 0,
    updateOne: (r) => r.matchedCount === 0,
    updateMany: (r) => r.matchedCount === 0,
    replaceOne: (r) => r.matchedCount === 0,
    findOneAndUpdate: (r) => r === null,
    deleteOne: (r) => r.deletedCount === 0,
    deleteMany: (r) => r.deletedCount === 0,
    findOneAndDelete: (r) => r === null,
    createIndex: (r, c) => c.listIndexes().length === 2,
    explain: (r) => r.executionStats.nReturned === 0,
};

for (const [name, want] of Object.entries(DROPPED)) {
    t.test(name + ": a collection dropped from a getter is not used afterwards", (a) => {
        const { db, c } = make();
        const h = dropper(db);
        const r = CALLS[name](c, h);
        a.eq(h.got, "done", "dropped inside the call");
        a.ok(want(r, c), name + " saw the drop: " + JSON.stringify(r));
        db.close();
    });
}

t.test("dropIndex: a collection dropped from a getter is reported as missing", (a) => {
    const { db, c } = make();
    c.createIndex({ a: 1 });
    const h = dropper(db);
    a.throws(() => c.dropIndex(onGet(h, "a", 1)), /not found/);
    db.close();
});

t.test("createCollection: close and a same-named create from an option getter", (a) => {
    const { db } = make();
    const h = closer(db);
    db.createCollection("n", onGet(h, "x", 1));
    refused(a, h);
    const again = trap(() => db.createCollection("m"));
    a.throws(() => db.createCollection("m", onGet(again, "x", 1)), /already exists/);
    db.close();
});

const FILES = {
    "db.persist": (db, c, dir, h) => db.persist(dir + "/a", onGet(h, "fsync", false)),
    "db.load": async (db, c, dir, h) => { await db.persist(dir + "/a"); return db.load(dir + "/a", onGet(h, "merge", true)); },
    "collection.persist": (db, c, dir, h) => c.persist(dir + "/a", onGet(h, "fsync", false)),
};
for (const [name, call] of Object.entries(FILES)) {
    t.test(name + ": close from an option getter is refused", async (a) => {
        const dir = String(file.makeTempDir("docdb_hook_"));
        try {
            const { db, c } = make();
            const h = closer(db);
            await call(db, c, dir, h);
            refused(a, h);
            db.close();
        } finally { file.removeAll(dir); }
    });
}

t.test("collection.persist: a collection dropped from an option getter is not read", async (a) => {
    const dir = String(file.makeTempDir("docdb_hook_"));
    try {
        const { db, c } = make();
        const d = dropper(db);
        const r = await c.persist(dir + "/c", onGet(d, "fsync", false));
        a.eq(r.documents, 0, "persist saw the drop");
        db.close();
    } finally { file.removeAll(dir); }
});

for (const what of ["Database", "Collection"]) {
    t.test(what + ".watch: close from an option getter is refused", (a) => {
        const { db, c } = make();
        const h = closer(db);
        const s = (what === "Database" ? db : c).watch([], onGet(h, "fullDocument", "default"));
        refused(a, h);
        s.close();
        db.close();
    });
}

t.test("aggregate: a collection dropped from a pipeline getter is not read", async (a) => {
    const { db, c } = make();
    const h = dropper(db);
    const r = await c.aggregate([onGet(h, "$match", { a: 1 })]);
    a.eq(h.got, "done");
    a.eq(r.length, 0);
    db.close();
});

t.test("listCollections: no prototype setter runs while the list is built", (a) => {
    const { db } = make();
    let hits = 0;
    const r = withSetter(Array.prototype, 0, () => { hits++; db.close(); }, () => db.listCollections());
    a.eq(hits, 0, "setter calls");
    a.deep(r, ["c"]);
    db.close();
});

t.test("explain: no prototype setter runs while the plan is built", (a) => {
    const { db, c } = make();
    c.createIndex({ a: 1 });
    c.createIndex({ b: 1 });
    let hits = 0;
    const r = withSetter(Array.prototype, 0, () => { hits++; db.dropCollection("c"); }, () => c.explain({ $or: [{ a: 1 }, { b: 1 }] }));
    a.eq(hits, 0, "setter calls");
    a.ok(r.queryPlanner.winningPlan, "plan");
    db.close();
});

const PATTERNS = [{ _id: 1, r: /a/, a: 1 }, { _id: 2, r: /b/, a: 2 }];
const READS = {
    find: (c) => c.find(),
    findOne: (c) => c.findOne(),
    findOneAndUpdate: (c) => c.findOneAndUpdate({ _id: 1 }, { $set: { a: 3 } }),
    findOneAndUpdateAfter: (c) => c.findOneAndUpdate({ _id: 1 }, { $set: { a: 3 } }, { returnDocument: "after" }),
    findOneAndDelete: (c) => c.findOneAndDelete({ _id: 1 }),
    explain: (c) => c.explain({ r: /a/ }),
    distinct: (c) => c.distinct("r"),
    aggregate: (c) => c.aggregate([{ $match: { a: { $gt: 0 } } }]),
};
for (const [name, call] of Object.entries(READS)) {
    t.test(name + ": close or drop from the RegExp constructor while a pattern is decoded", async (a) => {
        for (const mk of [closer, dropper]) {
            const { db, c } = make(PATTERNS);
            const h = mk(db);
            let r;
            const changes = mk === dropper && (name === "findOneAndUpdate" || name === "findOneAndDelete");
            try {
                r = await withRegExp(h.run, () => call(c));
                a.ok(!changes && r !== undefined, "returned");
            } catch (e) {
                a.ok(changes && /changed while/.test(e.message), name + " threw " + e.message);
            }
            if (name !== "distinct") a.ok(h.n > 0, "the constructor ran");
            if (mk === closer && h.n) a.ok(!db.closed, "close refused: " + h.got);
            db.close();
        }
    });
}

for (const [name, call] of [["findOneAndUpdate", (c) => c.findOneAndUpdate({ _id: 1 }, { $set: { a: 3 } })], ["findOneAndDelete", (c) => c.findOneAndDelete({ _id: 1 })]]) {
    t.test(name + ": a write from the RegExp constructor before the document is changed leaves it to the caller", async (a) => {
        const { db, c } = make(PATTERNS);
        const h = trap(() => c.deleteOne({ _id: 1 }));
        await a.rejects(withRegExp(h.run, () => call(c)), /changed while/);
        a.eq(c.countDocuments(), 1);
        db.close();
    });
}

t.test("listIndexes: a drop from the RegExp constructor while a filter is decoded", async (a) => {
    const { db, c } = make();
    c.createIndex({ a: 1 }, { partialFilterExpression: { r: { $eq: /x/ } } });
    c.createIndex({ b: 1 });
    const h = dropper(db);
    const r = await withRegExp(h.run, () => c.listIndexes());
    a.eq(r.length, 3);
    a.eq(r[2].name, "b_1");
    db.close();
});

t.test("change stream: stream.close, db.close and drop from the RegExp constructor while an event is decoded", async (a) => {
    for (const act of ["stream", "db", "drop"]) {
        const { db, c } = make([]);
        const s = c.watch();
        c.insertMany(PATTERNS);
        const h = trap(() => (act === "stream" ? s.close() : act === "db" ? db.close() : db.dropCollection("c")));
        const ev = await withRegExp(h.run, () => s.tryNext());
        a.eq(ev.operationType, "insert", act);
        a.eq(ev.documentKey._id, 1, act);
        s.close();
        db.close();
    }
});

await t.run();

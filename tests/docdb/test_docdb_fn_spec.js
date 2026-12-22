// covers: contract dyna:docdb.* -- function-level spec for Database, Collection, ChangeStream, ObjectId, and DocDBError
import { Database, Collection, ChangeStream, ObjectId, DocDBError } from "dyna:docdb";
import { makeTempDir, removeAll } from "dyna:file";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:docdb");

let rootDir = null;
let snapSeq = 0;

function nextSnap(prefix = "snap") {
    return `${rootDir}/${prefix}_${++snapSeq}.dynadoc`;
}

m.beforeAll(() => {
    rootDir = makeTempDir("dyna-docdb-spec-");
});

m.afterAll(() => {
    if (rootDir) {
        removeAll(rootDir);
        rootDir = null;
    }
});

// ============================================================================
// ObjectId
// ============================================================================
m.cls("ObjectId", (c) => {
    c.fn("constructor", (t) => {
        t.it("generates fresh ids and clones from 24-hex string, 12-byte Uint8Array, or ObjectId", (a) => {
            const id1 = new ObjectId();
            const id2 = new ObjectId();
            a.expect(id1 instanceof ObjectId).toBe(true);
            a.expect(id1.toHexString()).toMatch(/^[0-9a-f]{24}$/);
            a.expect(id1.equals(id2)).toBe(false);

            const hex = id1.toHexString();
            const fromHex = new ObjectId(hex);
            const fromObj = new ObjectId(id1);
            const bytes = new Uint8Array(12);
            for (let i = 0; i < 12; i++) {
                bytes[i] = parseInt(hex.slice(i * 2, i * 2 + 2), 16);
            }
            const fromBytes = new ObjectId(bytes);

            a.expect(fromHex.equals(id1)).toBe(true);
            a.expect(fromHex.equals(hex)).toBe(true);
            a.expect(fromObj.equals(id1)).toBe(true);
            a.expect(fromBytes.equals(id1)).toBe(true);
            a.expect(fromBytes.toHexString()).toBe(hex);

            const ts = id1.getTimestamp();
            a.expect(ts instanceof Date).toBe(true);
            a.expect(Number.isFinite(ts.getTime())).toBe(true);

            a.throws(() => new ObjectId("not-valid-hex"), TypeError);
            a.throws(() => new ObjectId(new Uint8Array(5)), TypeError);
        });
    });

    c.fn("equals", (t) => {
        t.it("compares ObjectId instances and hex strings accurately", (a) => {
            const fixedHex = "0123456789abcdef01234567";
            const id = new ObjectId(fixedHex);
            a.expect(id.equals(fixedHex)).toBe(true);
            a.expect(id.equals(fixedHex.toUpperCase())).toBe(true);
            a.expect(id.equals("000000000000000000000000")).toBe(false);
            a.expect(id.equals("invalid")).toBe(false);
        });
    });

    c.fn("getTimestamp", (t) => {
        t.it("decodes embedded big-endian unix seconds timestamp", (a) => {
            // 0x5f5e1000 == 1600000000 seconds -> 2020-09-13T12:26:40.000Z
            const id = new ObjectId("5f5e10000000000000000000");
            a.expect(id.getTimestamp().getTime()).toBe(1600000000 * 1000);
        });
    });
});

// ============================================================================
// DocDBError
// ============================================================================
m.cls("DocDBError", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs with message and code, mapping known and unknown codes to codeName", (a) => {
            const e1 = new DocDBError("dup key", 11000);
            a.expect(e1 instanceof Error).toBe(true);
            a.expect(e1 instanceof DocDBError).toBe(true);
            a.expect(e1.message).toBe("dup key");
            a.expect(e1.code).toBe(11000);
            a.expect(e1.codeName).toBe("DuplicateKey");

            const e2 = new DocDBError("unknown", 999999);
            a.expect(e2.code).toBe(999999);
            a.expect(e2.codeName).toBe("UnknownError");

            const e3 = new DocDBError();
            a.expect(e3 instanceof DocDBError).toBe(true);
        });
    });
});

// ============================================================================
// Database
// ============================================================================
m.cls("Database", (c) => {
    c.fn("constructor", (t) => {
        t.it("creates named or default database with strict option validation", (a) => {
            const db1 = new Database();
            try {
                a.expect(db1.name).toBe("test");
                a.expect(db1.closed).toBe(false);
            } finally {
                db1.close();
            }
            a.expect(db1.closed).toBe(true);

            const db2 = new Database({ name: "appdb", changeStreamCapacity: 32 });
            try {
                a.expect(db2.name).toBe("appdb");
            } finally {
                db2.dispose();
            }
            a.expect(db2.closed).toBe(true);

            a.throws(() => new Database({ name: "bad", unknownOpt: true }), TypeError);
            a.throws(() => new Database({ name: "bad", changeStreamCapacity: -1 }), DocDBError);
        });

        t.it("supports explicit Symbol.dispose resource management", (a) => {
            let refDb;
            {
                using db = new Database({ name: "scoped" });
                refDb = db;
                a.expect(db.closed).toBe(false);
                db.collection("items").insertOne({ k: 1 });
            }
            a.expect(refDb.closed).toBe(true);
            a.throws(() => refDb.listCollections(), TypeError);
        });
    });

    c.fn("collection", (t) => {
        t.it("returns handles lazily without creating collection until write, and rejects direct Collection()", (a) => {
            a.throws(() => new Collection(), TypeError);
            const db = new Database({ name: "colldb" });
            try {
                const col = db.collection("users");
                a.expect(col instanceof Collection).toBe(true);
                a.expect(col.name).toBe("users");
                a.expect(db.listCollections()).toEqual([]);
                a.expect(col.find()).toEqual([]);
                a.expect(col.countDocuments()).toBe(0);
                a.expect(col.estimatedDocumentCount()).toBe(0);
                a.expect(db.listCollections()).toEqual([]);

                col.insertOne({ name: "ada" });
                a.expect(db.listCollections()).toEqual(["users"]);
            } finally {
                db.close();
            }
        });
    });

    c.fn("createCollection", (t) => {
        t.it("creates empty collection with options and rejects duplicates with NamespaceExists 48", (a) => {
            const db = new Database({ name: "createdb" });
            try {
                const col = db.createCollection("events", { changeStreamCapacity: 16 });
                a.expect(col.name).toBe("events");
                a.expect(db.listCollections()).toEqual(["events"]);

                let caught = null;
                try {
                    db.createCollection("events");
                } catch (err) {
                    caught = err;
                }
                a.expect(caught instanceof DocDBError).toBe(true);
                a.expect(caught.code).toBe(48);
                a.expect(caught.codeName).toBe("NamespaceExists");

                a.throws(() => db.createCollection("x", { bogus: 1 }), TypeError);
            } finally {
                db.close();
            }
        });
    });

    c.fn("dropCollection", (t) => {
        t.it("drops existing collection and returns false for missing ones", (a) => {
            const db = new Database({ name: "dropdb" });
            try {
                a.expect(db.dropCollection("missing")).toBe(false);
                db.collection("c1").insertOne({ a: 1 });
                a.expect(db.dropCollection("c1")).toBe(true);
                a.expect(db.dropCollection("c1")).toBe(false);
                a.expect(db.listCollections()).toEqual([]);
            } finally {
                db.close();
            }
        });
    });

    c.fn("stats", (t) => {
        t.it("reports collections, documents, dataBytes, indexes, indexEntries, retiredBytes, pinnedSnapshots", (a) => {
            const db = new Database({ name: "statsdb" });
            try {
                const col = db.collection("docs");
                col.createIndex({ x: 1 });
                col.insertMany([{ x: 1 }, { x: 2 }, { x: 3 }]);
                const st = db.stats();
                a.expect(st.collections).toBe(1);
                a.expect(st.documents).toBe(3);
                a.expect(st.dataBytes).toBeGreaterThan(0);
                a.expect(st.indexes).toBeGreaterThanOrEqual(1);
                a.expect(st.indexEntries).toBeGreaterThanOrEqual(3);
                a.expect(typeof st.retiredBytes).toBe("number");
                a.expect(st.pinnedSnapshots).toBe(0);
            } finally {
                db.close();
            }
        });
    });

    c.fn("persist", (t) => {
        t.it("persists whole database and reloads via static Database.load and instance db.load with merge", async (a) => {
            const p1 = nextSnap("db_full");
            const p2 = nextSnap("db_merge");
            const db1 = new Database({ name: "persisted" });
            try {
                const users = db1.collection("users");
                users.createIndex({ email: 1 }, { unique: true });
                users.insertMany([
                    { _id: "u1", email: "a@x.test", score: 10 },
                    { _id: "u2", email: "b@x.test", score: 20 },
                ]);
                db1.collection("meta").insertOne({ _id: "m1", ver: 1 });

                const res = await db1.persist(p1, { fsync: false });
                a.expect(res.path).toBe(p1);
                a.expect(res.bytes).toBeGreaterThan(0);
                a.expect(res.collections).toBe(2);
                a.expect(res.documents).toBe(3);
            } finally {
                db1.close();
            }

            const loaded = await Database.load({ path: p1 });
            try {
                a.expect(loaded.name).toBe("persisted");
                a.expect(loaded.listCollections().sort()).toEqual(["meta", "users"]);
                const u = loaded.collection("users");
                a.expect(u.countDocuments()).toBe(2);
                a.expect(u.listIndexes().some((ix) => ix.name === "email_1" && ix.unique === true)).toBe(true);

                // Persist another collection separately and merge into loaded
                const db2 = new Database({ name: "other" });
                try {
                    db2.collection("extra").insertOne({ _id: "e1", ok: true });
                    await db2.persist(p2, { fsync: false });
                } finally {
                    db2.close();
                }

                const mres = await loaded.load(p2, { merge: true });
                a.expect(mres.collections).toBe(1);
                a.expect(mres.documents).toBe(1);
                a.expect(loaded.listCollections().sort()).toEqual(["extra", "meta", "users"]);

                // Replace mode (merge: false) replaces all collections
                await loaded.load(p2, { merge: false });
                a.expect(loaded.listCollections()).toEqual(["extra"]);
            } finally {
                loaded.close();
            }
        });
    });

    c.fn("watch", (t) => {
        t.it("streams events across all collections including drop without ending the stream", async (a) => {
            const db = new Database({ name: "watchdb" });
            const cs = db.watch();
            try {
                a.expect(cs instanceof ChangeStream).toBe(true);
                a.expect(cs.closed).toBe(false);
                a.expect(typeof cs.resumeToken._data).toBe("string");

                db.collection("a").insertOne({ _id: 1, v: "x" });
                db.collection("b").insertOne({ _id: 2, v: "y" });
                db.dropCollection("a");

                const e1 = cs.tryNext();
                const e2 = cs.tryNext();
                const e3 = cs.tryNext();
                a.expect(e1.operationType).toBe("insert");
                a.expect(e1.ns).toEqual({ db: "watchdb", coll: "a" });
                a.expect(e2.operationType).toBe("insert");
                a.expect(e2.ns).toEqual({ db: "watchdb", coll: "b" });
                a.expect(e3.operationType).toBe("drop");
                a.expect(e3.ns).toEqual({ db: "watchdb", coll: "a" });
                a.expect(cs.closed).toBe(false);
            } finally {
                cs.close();
                db.close();
            }
        });
    });
});

// ============================================================================
// Collection
// ============================================================================
m.cls("Collection", (c) => {
    c.fn("insertOne", (t) => {
        t.it("inserts documents, generates ObjectId without mutating caller object, and rejects duplicate _id", (a) => {
            const db = new Database({ name: "ins1" });
            try {
                const col = db.collection("items");
                const src = { name: "widget", qty: 5 };
                const r1 = col.insertOne(src);
                a.expect(r1.acknowledged).toBe(true);
                a.expect(r1.insertedId instanceof ObjectId).toBe(true);
                a.expect("_id" in src).toBe(false);

                const r2 = col.insertOne({ _id: "custom-1", name: "bolt" });
                a.expect(r2.insertedId).toBe("custom-1");

                let caught = null;
                try {
                    col.insertOne({ _id: "custom-1", name: "dup" });
                } catch (err) {
                    caught = err;
                }
                a.expect(caught instanceof DocDBError).toBe(true);
                a.expect(caught.code).toBe(11000);
            } finally {
                db.close();
            }
        });
    });

    c.fn("insertMany", (t) => {
        t.it("supports ordered (stop on error) and unordered (continue past duplicates) inserts", (a) => {
            const db = new Database({ name: "insm" });
            try {
                const col = db.collection("items");
                const ok = col.insertMany([{ _id: 1, v: "a" }, { _id: 2, v: "b" }]);
                a.expect(ok.acknowledged).toBe(true);
                a.expect(ok.insertedCount).toBe(2);
                a.expect(ok.insertedIds[0]).toBe(1);
                a.expect(ok.insertedIds[1]).toBe(2);

                // Ordered stops at index 1
                let errOrd = null;
                try {
                    col.insertMany([{ _id: 3 }, { _id: 1 }, { _id: 4 }], { ordered: true });
                } catch (e) {
                    errOrd = e;
                }
                a.expect(errOrd instanceof DocDBError).toBe(true);
                a.expect(errOrd.writeErrors.length).toBe(1);
                a.expect(errOrd.writeErrors[0].index).toBe(1);
                a.expect(col.findOne({ _id: 3 })).not.toBeNull();
                a.expect(col.findOne({ _id: 4 })).toBeNull();

                // Unordered inserts index 2 even though index 0 fails
                let errUnord = null;
                try {
                    col.insertMany([{ _id: 1 }, { _id: 5 }, { _id: 2 }, { _id: 6 }], { ordered: false });
                } catch (e) {
                    errUnord = e;
                }
                a.expect(errUnord instanceof DocDBError).toBe(true);
                a.expect(errUnord.writeErrors.length).toBe(2);
                a.expect(col.findOne({ _id: 5 })).not.toBeNull();
                a.expect(col.findOne({ _id: 6 })).not.toBeNull();
            } finally {
                db.close();
            }
        });
    });

    c.fn("find", (t) => {
        t.it("supports query operators, projections, sort, skip, and limit", (a) => {
            const db = new Database({ name: "finddb" });
            try {
                const col = db.collection("products");
                col.insertMany([
                    { _id: 1, name: "apple", price: 10, tags: ["fruit", "red"], meta: { w: 100 } },
                    { _id: 2, name: "banana", price: 20, tags: ["fruit", "yellow"], meta: { w: 120 } },
                    { _id: 3, name: "carrot", price: 15, tags: ["veg", "orange"], meta: { w: 80 } },
                    { _id: 4, name: "date", price: 30, tags: ["fruit"], meta: { w: 50 } },
                ]);

                const r1 = col.find(
                    { $and: [{ price: { $gte: 10, $lte: 20 } }, { tags: { $in: ["fruit", "veg"] } }] },
                    { projection: { name: 1, price: 1, _id: 0 }, sort: { price: -1 }, skip: 1, limit: 2 }
                );
                a.expect(r1).toEqual([
                    { name: "carrot", price: 15 },
                    { name: "apple", price: 10 },
                ]);

                a.expect(col.find({ tags: { $size: 1 } }).map((d) => d._id)).toEqual([4]);
                a.expect(col.find({ tags: { $all: ["fruit", "red"] } }).map((d) => d._id)).toEqual([1]);
                a.expect(col.find({ name: { $regex: "^[ab]", $options: "i" } }, { sort: { _id: 1 } }).map((d) => d._id)).toEqual([1, 2]);
                a.expect(col.find({ price: { $mod: [10, 0] } }, { sort: { _id: 1 } }).map((d) => d._id)).toEqual([1, 2, 4]);
                a.expect(col.find({ "meta.w": { $not: { $gt: 90 } } }, { sort: { _id: 1 } }).map((d) => d._id)).toEqual([3, 4]);
                a.expect(col.find({ $nor: [{ price: { $lt: 25 } }] }).map((d) => d._id)).toEqual([4]);

                // Mixed projection throws ProjectionMixed 31254
                let mixErr = null;
                try {
                    col.find({}, { projection: { name: 1, price: 0 } });
                } catch (e) {
                    mixErr = e;
                }
                a.expect(mixErr instanceof DocDBError).toBe(true);
                a.expect(mixErr.code).toBe(31254);
            } finally {
                db.close();
            }
        });
    });

    c.fn("findOne", (t) => {
        t.it("returns first match respecting sort and projection, or null", (a) => {
            const db = new Database({ name: "find1" });
            try {
                const col = db.collection("nums");
                col.insertMany([{ _id: 1, v: 30 }, { _id: 2, v: 10 }, { _id: 3, v: 20 }]);
                const lowest = col.findOne({}, { sort: { v: 1 }, projection: { v: 1 } });
                a.expect(lowest).toEqual({ _id: 2, v: 10 });
                a.expect(col.findOne({ v: 999 })).toBeNull();
            } finally {
                db.close();
            }
        });
    });

    c.fn("countDocuments", (t) => {
        t.it("counts matches with skip/limit and estimatedDocumentCount reports total", (a) => {
            const db = new Database({ name: "cnt" });
            try {
                const col = db.collection("c");
                col.createIndex({ grp: 1 });
                col.insertMany([
                    { _id: 1, grp: "a" },
                    { _id: 2, grp: "a" },
                    { _id: 3, grp: "a" },
                    { _id: 4, grp: "b" },
                ]);
                a.expect(col.estimatedDocumentCount()).toBe(4);
                a.expect(col.countDocuments({ grp: "a" })).toBe(3);
                a.expect(col.countDocuments({ grp: "a" }, { skip: 1, limit: 1 })).toBe(1);
                a.expect(col.countDocuments({ grp: "z" })).toBe(0);
            } finally {
                db.close();
            }
        });
    });

    c.fn("distinct", (t) => {
        t.it("returns distinct scalar and unwound array element values in first-seen order", (a) => {
            const db = new Database({ name: "dist" });
            try {
                const col = db.collection("d");
                col.insertMany([
                    { _id: 1, grp: "x", tags: ["a", "b"] },
                    { _id: 2, grp: "x", tags: ["b", "c"] },
                    { _id: 3, grp: "y", tags: ["c", "d"] },
                ]);
                a.expect(col.distinct("tags", { grp: "x" })).toEqual(["a", "b", "c"]);
                a.expect(col.distinct("grp")).toEqual(["x", "y"]);
            } finally {
                db.close();
            }
        });
    });

    c.fn("updateOne", (t) => {
        t.it("applies update operators, sort selection, and upsert with $setOnInsert", (a) => {
            const db = new Database({ name: "upd1" });
            try {
                const col = db.collection("u");
                col.insertMany([
                    { _id: 1, n: 10, m: 3, arr: [1, 2], tags: ["a"], extra: "drop" },
                    { _id: 2, n: 5, m: 4, arr: [3], tags: ["x"] },
                ]);
                const r1 = col.updateOne(
                    {},
                    {
                        $inc: { n: 2 },
                        $mul: { m: 2 },
                        $push: { arr: { $each: [9, 8], $sort: 1 } },
                        $addToSet: { tags: "y" },
                        $unset: { extra: "" },
                        $currentDate: { updatedAt: true },
                    },
                    { sort: { n: 1 } }
                );
                a.expect(r1.matchedCount).toBe(1);
                a.expect(r1.modifiedCount).toBe(1);
                const doc2 = col.findOne({ _id: 2 });
                a.expect(doc2.n).toBe(7);
                a.expect(doc2.m).toBe(8);
                a.expect(doc2.arr).toEqual([3, 8, 9]);
                a.expect(doc2.tags).toEqual(["x", "y"]);
                a.expect(doc2.updatedAt instanceof Date).toBe(true);

                // Conflicting update operators on the same field throw DocDBError code 40
                a.throws(() => col.updateOne({ _id: 2 }, { $inc: { n: 1 }, $mul: { n: 2 } }), DocDBError);

                // Upsert
                const r2 = col.updateOne(
                    { _id: 99, tag: "new" },
                    { $set: { v: 1 }, $setOnInsert: { created: true } },
                    { upsert: true }
                );
                a.expect(r2.upsertedCount).toBe(1);
                a.expect(r2.upsertedId).toBe(99);
                a.expect(col.findOne({ _id: 99 })).toEqual({ _id: 99, created: true, tag: "new", v: 1 });
            } finally {
                db.close();
            }
        });
    });

    c.fn("updateMany", (t) => {
        t.it("updates all matched documents and supports $min, $max, $rename, $pull, $pullAll, $pop", (a) => {
            const db = new Database({ name: "updm" });
            try {
                const col = db.collection("u");
                col.insertMany([
                    { _id: 1, score: 50, oldName: "a", items: [1, 2, 3, 4], stack: [10, 20] },
                    { _id: 2, score: 10, oldName: "b", items: [2, 5, 6], stack: [30, 40] },
                ]);
                const r = col.updateMany(
                    {},
                    {
                        $min: { score: 30 },
                        $max: { floor: 20 },
                        $rename: { oldName: "newName" },
                        $pullAll: { items: [2] },
                        $pop: { stack: 1 },
                    }
                );
                a.expect(r.matchedCount).toBe(2);
                a.expect(r.modifiedCount).toBe(2);
                const d1 = col.findOne({ _id: 1 });
                a.expect(d1.score).toBe(30);
                a.expect(d1.floor).toBe(20);
                a.expect(d1.newName).toBe("a");
                a.expect("oldName" in d1).toBe(false);
                a.expect(d1.items).toEqual([1, 3, 4]);
                a.expect(d1.stack).toEqual([10]);
            } finally {
                db.close();
            }
        });
    });

    c.fn("replaceOne", (t) => {
        t.it("replaces whole document preserving _id, supports upsert, and rejects changing _id with 66", (a) => {
            const db = new Database({ name: "rep1" });
            try {
                const col = db.collection("r");
                col.insertOne({ _id: "k1", a: 1, b: 2 });
                const res = col.replaceOne({ _id: "k1" }, { c: 3 });
                a.expect(res.matchedCount).toBe(1);
                a.expect(res.modifiedCount).toBe(1);
                a.expect(col.findOne({ _id: "k1" })).toEqual({ _id: "k1", c: 3 });

                let immErr = null;
                try {
                    col.replaceOne({ _id: "k1" }, { _id: "k2", c: 4 });
                } catch (e) {
                    immErr = e;
                }
                a.expect(immErr instanceof DocDBError).toBe(true);
                a.expect(immErr.code).toBe(66);

                const up = col.replaceOne({ _id: "k3" }, { x: 10 }, { upsert: true });
                a.expect(up.upsertedCount).toBe(1);
                a.expect(col.findOne({ _id: "k3" })).toEqual({ _id: "k3", x: 10 });
            } finally {
                db.close();
            }
        });
    });

    c.fn("deleteOne", (t) => {
        t.it("deletes at most one matching document", (a) => {
            const db = new Database({ name: "del1" });
            try {
                const col = db.collection("d");
                col.insertMany([{ _id: 1, g: 1 }, { _id: 2, g: 1 }]);
                const r = col.deleteOne({ g: 1 });
                a.expect(r.acknowledged).toBe(true);
                a.expect(r.deletedCount).toBe(1);
                a.expect(col.countDocuments()).toBe(1);
                a.expect(col.deleteOne({ g: 99 }).deletedCount).toBe(0);
            } finally {
                db.close();
            }
        });
    });

    c.fn("deleteMany", (t) => {
        t.it("deletes all matching documents", (a) => {
            const db = new Database({ name: "delm" });
            try {
                const col = db.collection("d");
                col.insertMany([{ _id: 1, g: 1 }, { _id: 2, g: 1 }, { _id: 3, g: 2 }]);
                const r = col.deleteMany({ g: 1 });
                a.expect(r.deletedCount).toBe(2);
                a.expect(col.find().map((x) => x._id)).toEqual([3]);
            } finally {
                db.close();
            }
        });
    });

    c.fn("findOneAndUpdate", (t) => {
        t.it("returns before or after document with sort, projection, and upsert", (a) => {
            const db = new Database({ name: "foau" });
            try {
                const col = db.collection("f");
                col.insertMany([{ _id: 1, v: 10 }, { _id: 2, v: 20 }]);
                const before = col.findOneAndUpdate({}, { $inc: { v: 1 } }, { sort: { v: -1 }, returnDocument: "before" });
                a.expect(before).toEqual({ _id: 2, v: 20 });

                const after = col.findOneAndUpdate({ _id: 2 }, { $inc: { v: 5 } }, { returnDocument: "after", projection: { v: 1 } });
                a.expect(after).toEqual({ _id: 2, v: 26 });

                const upserted = col.findOneAndUpdate({ _id: 9 }, { $set: { v: 99 } }, { upsert: true, returnDocument: "after" });
                a.expect(upserted).toEqual({ _id: 9, v: 99 });
            } finally {
                db.close();
            }
        });
    });

    c.fn("findOneAndReplace", (t) => {
        t.it("replaces and returns before/after document with projection and upsert", (a) => {
            const db = new Database({ name: "foar" });
            try {
                const col = db.collection("f");
                col.insertOne({ _id: 1, a: 1 });
                const prev = col.findOneAndReplace({ _id: 1 }, { b: 2 }, { returnDocument: "before" });
                a.expect(prev).toEqual({ _id: 1, a: 1 });
                const next = col.findOneAndReplace({ _id: 1 }, { c: 3 }, { returnDocument: "after", projection: { c: 1, _id: 0 } });
                a.expect(next).toEqual({ c: 3 });
                const miss = col.findOneAndReplace({ _id: 99 }, { z: 1 });
                a.expect(miss).toBeNull();
            } finally {
                db.close();
            }
        });
    });

    c.fn("findOneAndDelete", (t) => {
        t.it("deletes first sorted match and returns projected document or null", (a) => {
            const db = new Database({ name: "foad" });
            try {
                const col = db.collection("f");
                col.insertMany([{ _id: 1, p: 5 }, { _id: 2, p: 1 }]);
                const del = col.findOneAndDelete({}, { sort: { p: 1 }, projection: { p: 1 } });
                a.expect(del).toEqual({ _id: 2, p: 1 });
                a.expect(col.countDocuments()).toBe(1);
                a.expect(col.findOneAndDelete({ _id: 99 })).toBeNull();
            } finally {
                db.close();
            }
        });
    });

    c.fn("bulkWrite", (t) => {
        t.it("executes all 6 op types in order and reports exact counts and upsertedIds", (a) => {
            const db = new Database({ name: "bulk" });
            try {
                const col = db.collection("b");
                const r = col.bulkWrite([
                    { insertOne: { document: { _id: 1, v: 10 } } },
                    { insertOne: { document: { _id: 2, v: 20 } } },
                    { updateOne: { filter: { _id: 1 }, update: { $inc: { v: 5 } } } },
                    { updateMany: { filter: { v: { $gte: 10 } }, update: { $set: { seen: true } } } },
                    { replaceOne: { filter: { _id: 3 }, replacement: { v: 30 }, upsert: true } },
                    { deleteOne: { filter: { _id: 2 } } },
                    { deleteMany: { filter: { v: 999 } } },
                ], { ordered: true });
                a.expect(r.acknowledged).toBe(true);
                a.expect(r.insertedCount).toBe(2);
                a.expect(r.matchedCount).toBe(3);
                a.expect(r.modifiedCount).toBe(3);
                a.expect(r.upsertedCount).toBe(1);
                a.expect(r.upsertedIds[4]).toBe(3);
                a.expect(r.deletedCount).toBe(1);
                a.expect(col.find({}, { sort: { _id: 1 } })).toEqual([
                    { _id: 1, seen: true, v: 15 },
                    { _id: 3, v: 30 },
                ]);
            } finally {
                db.close();
            }
        });
    });

    c.fn("createIndex", (t) => {
        t.it("creates unique, sparse, partial, and named indexes, lists them, and drops by name or keys", (a) => {
            const db = new Database({ name: "idx" });
            try {
                const col = db.collection("users");
                const n1 = col.createIndex({ email: 1 }, { name: "ux_email", unique: true, sparse: true });
                a.expect(n1).toBe("ux_email");
                // Idempotent with identical spec
                a.expect(col.createIndex({ email: 1 }, { name: "ux_email", unique: true, sparse: true })).toBe("ux_email");

                const n2 = col.createIndex(
                    { active: 1, score: -1 },
                    { partialFilterExpression: { active: true } }
                );
                a.expect(n2).toBe("active_1_score_-1");

                const list = col.listIndexes();
                a.expect(list[0].name).toBe("_id_");
                a.expect(list.length).toBe(3);

                // Sparse unique allows multiple docs missing email
                col.insertMany([{ _id: 1 }, { _id: 2 }, { _id: 3, email: "a@b.c" }]);
                a.throws(() => col.insertOne({ _id: 4, email: "a@b.c" }), DocDBError);

                // Cannot drop _id_
                a.throws(() => col.dropIndex("_id_"), DocDBError);
                col.dropIndex("ux_email");
                col.dropIndex({ active: 1, score: -1 });
                a.expect(col.listIndexes().length).toBe(1);
            } finally {
                db.close();
            }
        });
    });

    c.fn("explain", (t) => {
        t.it("reports IDHACK, IXSCAN, and COLLSCAN plans with executionStats", (a) => {
            const db = new Database({ name: "exp" });
            try {
                const col = db.collection("e");
                col.createIndex({ k: 1 });
                col.insertMany([{ _id: 1, k: 10, u: 1 }, { _id: 2, k: 20, u: 2 }]);

                const exId = col.explain({ _id: 1 });
                a.expect(exId.queryPlanner.namespace).toBe("exp.e");
                a.expect(exId.queryPlanner.winningPlan.stage).toBe("IDHACK");
                a.expect(exId.executionStats.nReturned).toBe(1);

                const exIx = col.explain({ k: 20 });
                a.expect(exIx.queryPlanner.winningPlan.stage).toBe("FETCH");
                a.expect(exIx.queryPlanner.winningPlan.inputStage.stage).toBe("IXSCAN");
                a.expect(exIx.executionStats.totalKeysExamined).toBe(1);

                const exColl = col.explain({ u: 2 });
                a.expect(exColl.queryPlanner.winningPlan.stage).toBe("COLLSCAN");
                a.expect(exColl.executionStats.totalDocsExamined).toBe(2);
            } finally {
                db.close();
            }
        });
    });

    c.fn("aggregate", (t) => {
        t.it("executes full pipeline stages: $match, $addFields, $project, $unwind, $group, $bucket, $sortByCount, $lookup, $facet, $replaceRoot, $count", async (a) => {
            const db = new Database({ name: "agg" });
            try {
                const orders = db.collection("orders");
                const customers = db.collection("customers");
                customers.insertMany([
                    { _id: "c1", name: "Ada" },
                    { _id: "c2", name: "Grace" },
                ]);
                orders.insertMany([
                    { _id: 1, cid: "c1", total: 100, tags: ["web", "vip"] },
                    { _id: 2, cid: "c1", total: 250, tags: ["mobile"] },
                    { _id: 3, cid: "c2", total: 50, tags: ["web"] },
                ]);

                const byCust = await orders.aggregate([
                    { $match: { total: { $gte: 50 } } },
                    { $group: { _id: "$cid", sum: { $sum: "$total" }, cnt: { $count: {} } } },
                    { $lookup: { from: "customers", localField: "_id", foreignField: "_id", as: "cust" } },
                    { $addFields: { custName: { $first: "$cust.name" } } },
                    { $project: { sum: 1, cnt: 1, custName: 1 } },
                    { $sort: { sum: -1 } },
                ]);
                a.expect(byCust).toEqual([
                    { _id: "c1", cnt: 2, custName: "Ada", sum: 350 },
                    { _id: "c2", cnt: 1, custName: "Grace", sum: 50 },
                ]);

                const faceted = await orders.aggregate([
                    {
                        $facet: {
                            byTag: [{ $unwind: "$tags" }, { $sortByCount: "$tags" }],
                            buckets: [{ $bucket: { groupBy: "$total", boundaries: [0, 100, 300], default: "high" } }],
                            totalCount: [{ $count: "n" }],
                        },
                    },
                ]);
                a.expect(faceted[0].totalCount).toEqual([{ n: 3 }]);
                a.expect(faceted[0].byTag[0]).toEqual({ _id: "web", count: 2 });
                a.expect(faceted[0].buckets.length).toBe(2);

                const replaced = await orders.aggregate([
                    { $match: { _id: 1 } },
                    { $replaceRoot: { newRoot: { label: { $concat: ["order-", { $toString: "$_id" }] }, doubled: { $multiply: ["$total", 2] } } } },
                ]);
                a.expect(replaced).toEqual([{ doubled: 200, label: "order-1" }]);
            } finally {
                db.close();
            }
        });
    });

    c.fn("watch", (t) => {
        t.it("streams collection events with updateLookup, pipeline filter, resumeAfter, asyncIterator, and close", async (a) => {
            a.throws(() => new ChangeStream(), TypeError);
            const db = new Database({ name: "cwatch" });
            try {
                const col = db.collection("items");
                const cs = col.watch(
                    [{ $match: { operationType: { $in: ["insert", "update"] } } }],
                    { fullDocument: "updateLookup" }
                );
                try {
                    const pNext = cs.next();
                    col.insertOne({ _id: 1, v: 10 });
                    const r1 = await pNext;
                    a.expect(r1.done).toBe(false);
                    a.expect(r1.value.operationType).toBe("insert");
                    a.expect(r1.value.fullDocument).toEqual({ _id: 1, v: 10 });

                    const token = cs.resumeToken;
                    col.updateOne({ _id: 1 }, { $set: { v: 20 } });
                    const r2 = cs.tryNext();
                    a.expect(r2.operationType).toBe("update");
                    a.expect(r2.fullDocument).toEqual({ _id: 1, v: 20 });

                    // Resume after first event should deliver the update event via for-await
                    const cs2 = col.watch([], { resumeAfter: token, fullDocument: "updateLookup" });
                    try {
                        const seen = [];
                        for await (const ev of cs2) {
                            seen.push(ev);
                            break;
                        }
                        a.expect(seen.length).toBe(1);
                        a.expect(seen[0].operationType).toBe("update");
                        a.expect(seen[0].documentKey).toEqual({ _id: 1 });
                    } finally {
                        await cs2.return();
                        a.expect(cs2.closed).toBe(true);
                    }
                } finally {
                    cs.close();
                }
            } finally {
                db.close();
            }
        });
    });

    c.fn("persist", (t) => {
        t.it("persists a single collection snapshot and drops collection cleanly", async (a) => {
            const p = nextSnap("coll_only");
            const db = new Database({ name: "cpersist" });
            try {
                const col = db.collection("solo");
                col.insertMany([{ _id: 1, x: "a" }, { _id: 2, x: "b" }]);
                const res = await col.persist(p, { fsync: false });
                a.expect(res.collections).toBe(1);
                a.expect(res.documents).toBe(2);
                a.expect(col.drop()).toBe(true);
                a.expect(col.drop()).toBe(false);
            } finally {
                db.close();
            }

            const reloaded = await Database.load({ path: p });
            try {
                a.expect(reloaded.listCollections()).toEqual(["solo"]);
                a.expect(reloaded.collection("solo").countDocuments()).toBe(2);
            } finally {
                reloaded.close();
            }
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Map oracle across CRUD, indexed queries, and snapshot reopen durability", async (a) => {
            const KEYS = ["k0", "k1", "k2", "k3", "k4", "k5", "k6", "k7"];
            const CATS = ["alpha", "beta", "gamma"];
            const createdDbs = [];

            try {
                verify.stateMachine(a, {
                    trials: 6,
                    steps: 35,
                    seed: 20261216,
                    create() {
                        const db = new Database({ name: "smdb" });
                        const col = db.collection("items");
                        col.createIndex({ cat: 1, val: -1 });
                        createdDbs.push(db);
                        return { db, col };
                    },
                    model() {
                        return new Map();
                    },
                    commands: [
                        {
                            name: "insertOrReplace",
                            run(sut, model, rng, asrt) {
                                const id = rng.pick(KEYS);
                                const doc = { _id: id, cat: rng.pick(CATS), val: rng.int(-50, 50) };
                                if (model.has(id)) {
                                    const r = sut.col.replaceOne({ _id: id }, { cat: doc.cat, val: doc.val });
                                    asrt.eq(r.matchedCount, 1);
                                } else {
                                    const r = sut.col.insertOne(doc);
                                    asrt.eq(r.insertedId, id);
                                }
                                model.set(id, doc);
                            },
                        },
                        {
                            name: "updateInc",
                            run(sut, model, rng, asrt) {
                                const id = rng.pick(KEYS);
                                const delta = rng.int(-10, 10);
                                const r = sut.col.updateOne({ _id: id }, { $inc: { val: delta } });
                                if (model.has(id)) {
                                    asrt.eq(r.matchedCount, 1);
                                    const prev = model.get(id);
                                    model.set(id, { ...prev, val: prev.val + delta });
                                } else {
                                    asrt.eq(r.matchedCount, 0);
                                }
                            },
                        },
                        {
                            name: "deleteOne",
                            run(sut, model, rng, asrt) {
                                const id = rng.pick(KEYS);
                                const r = sut.col.deleteOne({ _id: id });
                                if (model.has(id)) {
                                    asrt.eq(r.deletedCount, 1);
                                    model.delete(id);
                                } else {
                                    asrt.eq(r.deletedCount, 0);
                                }
                            },
                        },
                        {
                            name: "queryIndexed",
                            run(sut, model, rng, asrt) {
                                const cat = rng.pick(CATS);
                                const got = sut.col.find({ cat }, { sort: { val: -1, _id: 1 } });
                                const want = Array.from(model.values())
                                    .filter((d) => d.cat === cat)
                                    .sort((x, y) => (y.val - x.val) || (x._id < y._id ? -1 : x._id > y._id ? 1 : 0));
                                asrt.deep(got, want);
                                asrt.eq(sut.col.countDocuments({ cat }), want.length);
                            },
                        },
                    ],
                    invariant(sut, model, asrt) {
                        asrt.eq(sut.col.countDocuments(), model.size);
                        asrt.eq(sut.col.estimatedDocumentCount(), model.size);
                    },
                });

                // Persist and reopen each trial database to verify snapshot durability
                for (const db of createdDbs) {
                    const snapPath = nextSnap("sm_reopen");
                    const liveDocs = db.collection("items").find({}, { sort: { _id: 1 } });
                    await db.persist(snapPath, { fsync: false });
                    db.close();

                    const reopened = await Database.load({ path: snapPath });
                    try {
                        const got = reopened.collection("items").find({}, { sort: { _id: 1 } });
                        a.deep(got, liveDocs);
                    } finally {
                        reopened.close();
                    }
                }
            } finally {
                for (const db of createdDbs) {
                    if (!db.closed) db.close();
                }
            }
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new Database(x));
            const db = new Database({ name: "adv" });
            try {
                const col = db.collection("c");
                verify.hostileArgs(a, (x) => col.find({}, x));
                verify.hostileArgs(a, (x) => col.createIndex({ a: 1 }, x));
                verify.prototypeIntegrity(a, () => {
                    col.insertOne({ _id: 1, v: "ok" });
                    col.find({ v: "ok" });
                    col.updateOne({ _id: 1 }, { $set: { v: "ok2" } });
                    col.deleteOne({ _id: 1 });
                });
            } finally {
                db.close();
            }
        });
    });
});

m.run();

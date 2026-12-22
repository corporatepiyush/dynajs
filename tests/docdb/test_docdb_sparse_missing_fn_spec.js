// covers: contract dyna:docdb.Collection.createIndex -- sparse indexes on plain and nested missing keys/values
import { Database, DocDBError } from "dyna:docdb";
import { MaxKey, MinKey } from "dyna:serialize";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:docdb-sparse-missing");

function ids(arr) {
    return arr.map((d) => d._id).sort((a, b) => a - b);
}

function innerStage(col, flt, opts) {
    const wp = col.explain(flt, opts).queryPlanner.winningPlan;
    return wp.stage === "FETCH" && wp.inputStage ? wp.inputStage.stage : wp.stage;
}

m.cls("Collection", (c) => {
    c.fn("createIndex_sparse_plain", (t) => {
        t.it("distinguishes missing key from explicit null on plain documents and unique sparse indexes", (a) => {
            const db = new Database({ name: "sp_plain" });
            try {
                const ref = db.collection("ref");
                const col = db.collection("col");
                const data = [
                    { _id: 1 },
                    { _id: 2, k: undefined }, // JS undefined properties are omitted during BSON encode
                    { _id: 3, k: null },
                    { _id: 4, k: "" },
                    { _id: 5, k: 0 },
                    { _id: 6, k: false },
                    { _id: 7, k: [] },
                    { _id: 8, k: 10 },
                    { _id: 9, k: 20 },
                ];
                ref.insertMany(data);
                col.insertMany(data);
                col.createIndex({ k: 1 }, { sparse: true, unique: true });

                // Second missing-key doc allowed; second explicit null rejected by unique sparse index.
                col.insertOne({ _id: 10 });
                ref.insertOne({ _id: 10 });
                let dupThrew = false;
                try {
                    col.insertOne({ _id: 11, k: null });
                } catch (e) {
                    dupThrew = e instanceof DocDBError && e.code === 11000;
                }
                a.expect(dupThrew).toBe(true);

                // Every query must match unindexed reference collection identically.
                const queries = [
                    { k: null },
                    { k: { $exists: false } },
                    { k: { $exists: true } },
                    { k: { $ne: 10 } },
                    { k: 10 },
                    { k: { $gt: 5 } },
                    { k: { $in: [10, 20] } },
                    { k: { $in: [10, null] } },
                    { k: { $nin: [10, 20] } },
                    { k: { $type: "null" } },
                ];
                for (const q of queries) {
                    a.expect(ids(col.find(q))).toEqual(ids(ref.find(q)));
                    a.expect(col.countDocuments(q)).toBe(ref.countDocuments(q));
                }
                a.expect(innerStage(col, { k: null })).toBe("COLLSCAN");
                a.expect(innerStage(col, { k: { $exists: false } })).toBe("COLLSCAN");
                a.expect(innerStage(col, { k: 10 })).toBe("IXSCAN");
                a.expect(innerStage(col, { k: { $gt: 5 } })).toBe("IXSCAN");
                a.expect(col.find({ k: { $gt: 5 } }, { sort: { k: -1 } }).map((d) => d._id)).toEqual([9, 8]);
            } finally {
                db.close();
            }
        });

        t.it("handles compound sparse indexes when one or both keys are missing", (a) => {
            const db = new Database({ name: "sp_cmp" });
            try {
                const ref = db.collection("ref");
                const col = db.collection("col");
                const data = [
                    { _id: 1 },
                    { _id: 2, a: 1 },
                    { _id: 3, b: 2 },
                    { _id: 4, a: 1, b: 2 },
                    { _id: 5, a: null },
                    { _id: 6, b: null },
                    { _id: 7, a: 1, b: null },
                    { _id: 8, a: null, b: 2 },
                ];
                ref.insertMany(data);
                col.insertMany(data);
                col.createIndex({ a: 1, b: 1 }, { sparse: true });

                const qs = [
                    { a: 1 },
                    { a: 1, b: null },
                    { a: 1, b: 2 },
                    { a: null },
                    { a: null, b: 2 },
                    { b: 2 },
                    { a: { $exists: false }, b: { $exists: false } },
                ];
                for (const q of qs) {
                    a.expect(ids(col.find(q))).toEqual(ids(ref.find(q)));
                    a.expect(col.countDocuments(q)).toBe(ref.countDocuments(q));
                }
                a.expect(innerStage(col, { a: 1, b: null })).toBe("IXSCAN");
                a.expect(innerStage(col, { a: null, b: 2 })).toBe("COLLSCAN");
            } finally {
                db.close();
            }
        });
    });

    c.fn("createIndex_sparse_nested", (t) => {
        t.it("does not index missing nested parents, scalars, nulls, or empty object arrays", (a) => {
            const db = new Database({ name: "sp_nested" });
            try {
                const ref = db.collection("ref");
                const col = db.collection("col");
                const data = [
                    { _id: 1 },
                    { _id: 2, meta: null },
                    { _id: 3, meta: 42 },
                    { _id: 4, meta: {} },
                    { _id: 5, meta: { k: null } },
                    { _id: 6, meta: { k: 7 } },
                    { _id: 7, meta: [{}, {}] },
                    { _id: 8, meta: [{ k: 9 }, { k: 10 }] },
                    { _id: 9, meta: [{ k: 11 }, { k: 12 }] },
                ];
                ref.insertMany(data);
                col.insertMany(data);
                col.createIndex({ "meta.k": 1 }, { sparse: true, unique: true });

                // Mixed array with an element missing k emits null key for {} and collides on E11000 (MongoDB parity).
                let dupMixed = false;
                try {
                    col.insertOne({ _id: 19, meta: [{}, { k: 99 }] });
                } catch (e) {
                    dupMixed = e instanceof DocDBError && e.code === 11000;
                }
                a.expect(dupMixed).toBe(true);

                // Multiple docs missing meta.k (absent, null parent, scalar parent, empty obj, empty array objs) OK.
                col.insertMany([
                    { _id: 20, meta: null },
                    { _id: 21, meta: 99 },
                    { _id: 22, meta: {} },
                    { _id: 23, meta: [{}] },
                ]);
                ref.insertMany([
                    { _id: 20, meta: null },
                    { _id: 21, meta: 99 },
                    { _id: 22, meta: {} },
                    { _id: 23, meta: [{}] },
                ]);
                // Second explicit { meta: { k: null } } conflicts in unique sparse index.
                let dupNull = false;
                try {
                    col.insertOne({ _id: 24, meta: { k: null } });
                } catch (e) {
                    dupNull = e instanceof DocDBError && e.code === 11000;
                }
                a.expect(dupNull).toBe(true);

                const qs = [
                    { "meta.k": null },
                    { "meta.k": { $exists: false } },
                    { "meta.k": { $exists: true } },
                    { "meta.k": 7 },
                    { "meta.k": 9 },
                    { "meta.k": { $gte: 8 } },
                    { "meta.k": { $type: "null" } },
                ];
                for (const q of qs) {
                    a.expect(ids(col.find(q))).toEqual(ids(ref.find(q)));
                    a.expect(col.countDocuments(q)).toBe(ref.countDocuments(q));
                }
                a.expect(innerStage(col, { "meta.k": null })).toBe("COLLSCAN");
                a.expect(innerStage(col, { "meta.k": 7 })).toBe("IXSCAN");
                a.expect(innerStage(col, { "meta.k": { $gte: 8 } })).toBe("IXSCAN");

                // Numeric path segment, scalar arrays, [{ b: null }], and compound sparse unique.
                const numCol = db.collection("sp_num");
                numCol.createIndex({ "a.0": 1 }, { sparse: true });
                numCol.insertMany([
                    { _id: 1, a: [] },
                    { _id: 2, a: [10] },
                    { _id: 3, a: [null] },
                    { _id: 4, a: [{ 0: 20 }] },
                ]);
                a.expect(ids(numCol.find({ "a.0": 10 }))).toEqual([2]);
                a.expect(ids(numCol.find({ "a.0": 20 }))).toEqual([4]);
                a.expect(ids(numCol.find({ "a.0": null }))).toEqual([1, 3]);

                const arrCol = db.collection("sp_arr");
                arrCol.createIndex({ "a.b": 1 }, { sparse: true, unique: true });
                arrCol.insertMany([
                    { _id: 1, a: [1, 2, 3] },
                    { _id: 2, a: [] },
                    { _id: 3, a: [{ b: null }] },
                ]);
                arrCol.insertOne({ _id: 4, a: [4, 5] });
                let dupArrNull = false;
                try {
                    arrCol.insertOne({ _id: 5, a: [{ b: null }] });
                } catch (e) {
                    dupArrNull = e instanceof DocDBError && e.code === 11000;
                }
                a.expect(dupArrNull).toBe(true);

                // Compound sparse unique: { a: 1 } and { a: 1, b: null } collide on (1, null).
                const cmpU = db.collection("sp_cmp_u");
                cmpU.createIndex({ a: 1, b: 1 }, { sparse: true, unique: true });
                cmpU.insertOne({ _id: 1, a: 1 });
                cmpU.insertOne({ _id: 2 });
                cmpU.insertOne({ _id: 3 });
                let dupCmp = false;
                try {
                    cmpU.insertOne({ _id: 4, a: 1, b: null });
                } catch (e) {
                    dupCmp = e instanceof DocDBError && e.code === 11000;
                }
                a.expect(dupCmp).toBe(true);

                // Branchless DD_OP_TYPE (minKey/maxKey/missing) and cmp_ok (-0.0/+0.0/NaN/INT32 bounds).
                const edge = db.collection("cmp_edge");
                edge.insertMany([
                    { _id: 1, v: new MinKey() },
                    { _id: 2, v: new MaxKey() },
                    { _id: 3, v: -0.0 },
                    { _id: 4, v: NaN },
                    { _id: 5, v: 2147483647 },
                    { _id: 6 },
                ]);
                a.expect(ids(edge.find({ v: { $type: "minKey" } }))).toEqual([1]);
                a.expect(ids(edge.find({ v: { $type: "maxKey" } }))).toEqual([2]);
                a.expect(ids(edge.find({ v: { $gte: 0.0, $lte: 0.0 } }))).toEqual([3]);
                a.expect(ids(edge.find({ v: { $gt: -2147483648.5, $lt: 2147483647.5 } }))).toEqual([3, 5]);
                a.expect(ids(edge.find({ v: { $gte: NaN } }))).toEqual([4]);
                a.expect(ids(edge.find({ v: { $gt: NaN } }))).toEqual([]);
            } finally {
                db.close();
            }
        });
    });
});

m.run();

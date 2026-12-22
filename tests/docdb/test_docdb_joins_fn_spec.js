// covers: contract dyna:docdb.Collection.aggregate -- $lookup, $graphLookup, and version-keyed search cache
import { Database, DocDBError } from "dyna:docdb";
import { makeTempDir, removeAll } from "dyna:file";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:docdb-joins");

async function expectErrAsync(a, fn, code) {
    let threw = false;
    try {
        await fn();
    } catch (e) {
        threw = true;
        a.expect(e instanceof DocDBError).toBe(true);
        if (code !== undefined) a.expect(e.code).toBe(code);
    }
    a.expect(threw).toBe(true);
}

function idsOf(arr, key = "_id") {
    return arr.map((x) => x[key]).sort((p, q) => (p < q ? -1 : p > q ? 1 : 0));
}

m.cls("Collection", (c) => {
    c.fn("aggregate_lookup", (t) => {
        t.it("supports $lookup equality joins and rejects $join/$graphJoin aliases", async (a) => {
            const db = new Database({ name: "join_test" });
            try {
                const orders = db.collection("orders");
                const items = db.collection("items");
                items.insertMany([
                    { _id: 10, sku: "A", price: 12 },
                    { _id: 20, sku: "B", price: 25 },
                    { _id: 30, sku: "C", price: 40 },
                ]);
                orders.insertMany([
                    { _id: 1, sku: "A", qty: 2 },
                    { _id: 2, sku: "Z", qty: 1 },
                    { _id: 3, skus: ["B", "C"], qty: 3 },
                ]);

                const r1 = await orders.aggregate([
                    { $match: { _id: { $in: [1, 2] } } },
                    { $lookup: { from: "items", localField: "sku", foreignField: "sku", as: "prod" } },
                    { $sort: { _id: 1 } },
                ]);
                a.expect(r1.length).toBe(2);
                a.expect(r1[0].prod.length).toBe(1);
                a.expect(r1[0].prod[0]._id).toBe(10);
                a.expect(r1[1].prod.length).toBe(0);

                const r2 = await orders.aggregate([
                    { $match: { _id: 3 } },
                    { $lookup: { from: "items", localField: "skus", foreignField: "sku", as: "prod" } },
                ]);
                a.expect(idsOf(r2[0].prod)).toEqual([20, 30]);

                // Missing foreign collection yields empty array cleanly.
                const r3 = await orders.aggregate([
                    { $match: { _id: 1 } },
                    { $lookup: { from: "missing_coll", localField: "sku", foreignField: "sku", as: "prod" } },
                ]);
                a.expect(r3[0].prod).toEqual([]);

                // Removed aliases must be rejected as unrecognized stages (40324).
                await expectErrAsync(a, () => orders.aggregate([
                    { $join: { from: "items", localField: "sku", foreignField: "sku", as: "prod" } },
                ]), 40324);
                await expectErrAsync(a, () => orders.aggregate([
                    {
                        $graphJoin: {
                            from: "items",
                            startWith: "$sku",
                            connectFromField: "sku",
                            connectToField: "sku",
                            as: "prod",
                        },
                    },
                ]), 40324);
            } finally {
                db.close();
            }
        });
    });

    c.fn("aggregate_graphLookup", (t) => {
        t.it("traverses hierarchies, cycles, maxDepth, depthField overwrite, and array startWith", async (a) => {
            const db = new Database({ name: "graph_test" });
            try {
                const emp = db.collection("employees");
                emp.insertMany([
                    { _id: 1, name: "CEO", reportsTo: null, lvl: 99 },
                    { _id: 2, name: "VP", reportsTo: 1, lvl: 99 },
                    { _id: 3, name: "DirA", reportsTo: 2, lvl: 99 },
                    { _id: 4, name: "DirB", reportsTo: 2, lvl: 99 },
                    { _id: 5, name: "Eng", reportsTo: 3, lvl: 99 },
                ]);

                const up = await emp.aggregate([
                    { $match: { _id: 5 } },
                    {
                        $graphLookup: {
                            from: "employees",
                            startWith: "$reportsTo",
                            connectFromField: "reportsTo",
                            connectToField: "_id",
                            as: "chain",
                            depthField: "lvl",
                        },
                    },
                ]);
                a.expect(up.length).toBe(1);
                a.expect(idsOf(up[0].chain)).toEqual([1, 2, 3]);
                const byId = Object.fromEntries(up[0].chain.map((d) => [d._id, d.lvl]));
                a.expect(byId[3]).toBe(0);
                a.expect(byId[2]).toBe(1);
                a.expect(byId[1]).toBe(2);

                // maxDepth: 0 returns only direct hop via $graphLookup.
                const d0 = await emp.aggregate([
                    { $match: { _id: 5 } },
                    {
                        $graphLookup: {
                            from: "employees",
                            startWith: "$reportsTo",
                            connectFromField: "reportsTo",
                            connectToField: "_id",
                            as: "boss",
                            maxDepth: 0,
                        },
                    },
                ]);
                a.expect(idsOf(d0[0].boss)).toEqual([3]);

                // Missing / null startWith yields empty array.
                const none = await emp.aggregate([
                    { $match: { _id: 1 } },
                    {
                        $graphLookup: {
                            from: "employees",
                            startWith: "$reportsTo",
                            connectFromField: "reportsTo",
                            connectToField: "_id",
                            as: "chain",
                        },
                    },
                ]);
                a.expect(none[0].chain).toEqual([]);

                // Cycles and multi-edge arrays terminate without duplicates.
                const g = db.collection("nodes");
                g.insertMany([
                    { _id: "a", next: ["b", "c"], tag: "ok" },
                    { _id: "b", next: ["c", "d"], tag: "ok" },
                    { _id: "c", next: ["a"], tag: "skip" },
                    { _id: "d", next: ["a", "e"], tag: "ok" },
                    { _id: "e", next: [], tag: "ok" },
                ]);
                const cyc = await g.aggregate([
                    { $match: { _id: "a" } },
                    {
                        $graphLookup: {
                            from: "nodes",
                            startWith: "$next",
                            connectFromField: "next",
                            connectToField: "_id",
                            as: "reach",
                            depthField: "d",
                        },
                    },
                ]);
                a.expect(idsOf(cyc[0].reach)).toEqual(["a", "b", "c", "d", "e"]);
                const dmap = Object.fromEntries(cyc[0].reach.map((x) => [x._id, x.d]));
                a.expect(dmap.b).toBe(0);
                a.expect(dmap.c).toBe(0);
                a.expect(dmap.d).toBe(1);
                a.expect(dmap.a).toBe(1);
                a.expect(dmap.e).toBe(2);

                // restrictSearchWithMatch stops traversal through filtered-out node "c".
                const flt = await g.aggregate([
                    { $match: { _id: "a" } },
                    {
                        $graphLookup: {
                            from: "nodes",
                            startWith: ["b", "c"],
                            connectFromField: "next",
                            connectToField: "_id",
                            as: "reach",
                            restrictSearchWithMatch: { tag: { $regex: /^ok$/ } },
                        },
                    },
                ]);
                a.expect(idsOf(flt[0].reach)).toEqual(["a", "b", "d", "e"]);

                // Self-loop, startWith: "$_id", dotted array-of-objects connectFromField, nested array, multikey to.
                const net = db.collection("net");
                net.insertMany([
                    { _id: "x", keys: ["k1", "k2"], edges: [{ to: "y" }, { to: ["x", "z"] }] },
                    { _id: "y", keys: ["k3"], edges: [{ to: [["z", null]] }] },
                    { _id: "z", keys: ["k4"], edges: [] },
                ]);
                const rNet = await net.aggregate([
                    { $match: { _id: "x" } },
                    {
                        $graphLookup: {
                            from: "net",
                            startWith: "$_id",
                            connectFromField: "edges.to",
                            connectToField: "_id",
                            as: "reach",
                            depthField: "dep",
                        },
                    },
                ]);
                a.expect(idsOf(rNet[0].reach)).toEqual(["x", "y", "z"]);
                const rNetMap = Object.fromEntries(rNet[0].reach.map((d) => [d._id, d.dep]));
                a.expect(rNetMap.x).toBe(0);
                a.expect(rNetMap.y).toBe(1);
                a.expect(rNetMap.z).toBe(1);

                // maxDepth: 0 with depthField + missing from collection + inside $facet (with $regex).
                const d0df = await net.aggregate([
                    { $match: { _id: "x" } },
                    {
                        $facet: {
                            direct: [
                                {
                                    $graphLookup: {
                                        from: "net",
                                        startWith: "y",
                                        connectFromField: "edges.to",
                                        connectToField: "_id",
                                        as: "r",
                                        maxDepth: 0,
                                        depthField: "dep",
                                        restrictSearchWithMatch: { _id: { $regex: /^[yz]$/ } },
                                    },
                                },
                            ],
                            missing: [
                                {
                                    $graphLookup: {
                                        from: "no_such_coll",
                                        startWith: "$keys",
                                        connectFromField: "keys",
                                        connectToField: "keys",
                                        as: "r",
                                    },
                                },
                            ],
                        },
                    },
                ]);
                a.expect(d0df[0].direct[0].r.length).toBe(1);
                a.expect(d0df[0].direct[0].r[0]._id).toBe("y");
                a.expect(d0df[0].direct[0].r[0].dep).toBe(0);
                a.expect(d0df[0].missing[0].r).toEqual([]);
            } finally {
                db.close();
            }
        });

        t.it("validates $graphLookup options strictly", async (a) => {
            const db = new Database({ name: "graph_err" });
            try {
                const col = db.collection("c");
                const base = { from: "c", startWith: "$x", connectFromField: "x", connectToField: "_id", as: "out" };
                await expectErrAsync(a, () => col.aggregate([{ $graphLookup: { ...base, bogus: 1 } }]));
                await expectErrAsync(a, () => col.aggregate([{ $graphLookup: { ...base, maxDepth: -1 } }]));
                await expectErrAsync(a, () => col.aggregate([{ $graphLookup: { ...base, maxDepth: 1.5 } }]));
                await expectErrAsync(a, () => col.aggregate([{ $graphLookup: { ...base, maxDepth: NaN } }]));
                await expectErrAsync(a, () => col.aggregate([{ $graphLookup: { ...base, maxDepth: Infinity } }]));
                await expectErrAsync(a, () => col.aggregate([{ $graphLookup: { ...base, maxDepth: "1" } }]));
                await expectErrAsync(a, () => col.aggregate([{ $graphLookup: { ...base, depthField: "$bad" } }]));
                await expectErrAsync(a, () => col.aggregate([{ $graphLookup: { ...base, depthField: "_id" } }]));
                await expectErrAsync(a, () => col.aggregate([{ $graphLookup: { ...base, depthField: "" } }]));
                await expectErrAsync(a, () => col.aggregate([{ $graphLookup: { ...base, depthField: "a.b" } }]));
                await expectErrAsync(a, () => col.aggregate([{ $graphLookup: { ...base, as: "" } }]));
                await expectErrAsync(a, () => col.aggregate([{ $graphLookup: { ...base, as: "$bad" } }]));
                await expectErrAsync(a, () => col.aggregate([{ $graphLookup: { ...base, from: "" } }]));
                await expectErrAsync(
                    a,
                    () => col.aggregate([{ $graphLookup: { ...base, restrictSearchWithMatch: 123 } }]),
                );
            } finally {
                db.close();
            }
        });

        t.it("handles cached vector metrics, extremes, zero-norm, LRU, and FTS operators", async (a) => {
            const db = new Database({ name: "cache_edges" });
            try {
                const col = db.collection("vecs");
                col.insertMany([
                    { _id: 1, t: "alpha beta", t2: "gamma", e: [1, 0], e2: [1, 0], e3: [1], e4: [1], e5: [1] },
                    { _id: 2, t: "alpha delta", t2: "epsilon", e: [0, 0], e2: [1e200, 0], e3: [2], e4: [2], e5: [2] },
                    { _id: 3, t: "zeta", t2: "alpha", e: [3, 4], e2: [1e-200, 0], e3: [3], e4: [3], e5: [3] },
                ]);
                // Euclidean & dotProduct over cached matrix (cold then warm).
                for (let k = 0; k < 2; k++) {
                    const eu = await col.aggregate([
                        { $vectorSearch: { path: "e", queryVector: [1, 0], metric: "euclidean", limit: 3 } },
                    ]);
                    a.expect(eu[0]._id).toBe(1);
                    const dp = await col.aggregate([
                        { $vectorSearch: { path: "e", queryVector: [1, 1], metric: "dotProduct", limit: 3 } },
                    ]);
                    a.expect(dp[0]._id).toBe(3);
                }
                // Zero-norm skipped in cosine; extreme magnitudes handled without NaN/Inf.
                const cz = await col.aggregate([
                    { $vectorSearch: { path: "e", queryVector: [1, 0], metric: "cosine", limit: 3 } },
                ]);
                a.expect(cz.length).toBe(2);
                a.expect(cz.every((d) => d._id !== 2 && Number.isFinite(d._searchScore))).toBe(true);
                const ce = await col.aggregate([
                    { $vectorSearch: { path: "e2", queryVector: [1, 0], metric: "cosine", limit: 3 } },
                ]);
                a.expect(ce.length).toBe(3);
                a.expect(ce.every((d) => Number.isFinite(d._searchScore) && d._searchScore > 0.999999)).toBe(true);
                // 0 matching vectors (missing path) caches cleanly.
                const none = await col.aggregate([
                    { $vectorSearch: { path: "noVec", queryVector: [1, 0], limit: 2 } },
                ]);
                a.expect(none.length).toBe(0);
                // >4 distinct paths/dims exercise LRU eviction cleanly.
                for (const p of ["e", "e2", "e3", "e4", "e5"]) {
                    const qv = p === "e" || p === "e2" ? [1, 0] : [1];
                    const r = await col.aggregate([{ $vectorSearch: { path: p, queryVector: qv, limit: 1 } }]);
                    a.expect(r.length).toBe(1);
                }
                // Multi-field FTS cache shared across defaultOperator "or" vs "and" + replaceOne invalidation.
                const fOr = await col.aggregate([
                    { $search: { query: "alpha gamma", path: ["t", "t2"], defaultOperator: "or", limit: 5 } },
                ]);
                const fAnd = await col.aggregate([
                    { $search: { query: "alpha gamma", path: ["t", "t2"], defaultOperator: "and", limit: 5 } },
                ]);
                a.expect(fOr.length).toBe(3);
                a.expect(fAnd.length).toBe(1);
                a.expect(fAnd[0]._id).toBe(1);
                col.replaceOne({ _id: 1 }, { _id: 1, t: "replaced", t2: "only", e: [0, 1] });
                const fAfter = await col.aggregate([
                    { $search: { query: "alpha gamma", path: ["t", "t2"], defaultOperator: "and", limit: 5 } },
                ]);
                a.expect(fAfter.length).toBe(0);
            } finally {
                db.close();
            }
        });

        t.it("offloads >=2048 docs and composes with search stages and persist/load", async (a) => {
            const dir = makeTempDir("dyna-docdb-joins-");
            const path = `${dir}/snap.dynadoc`;
            const db = new Database({ name: "combo_joins" });
            try {
                const docs = db.collection("docs");
                const nodes = db.collection("nodes");
                const owners = db.collection("owners");

                owners.insertMany([
                    { _id: "o1", team: "alpha" },
                    { _id: "o2", team: "beta" },
                ]);
                nodes.insertMany([
                    { _id: "n1", parent: "n2", label: "leaf" },
                    { _id: "n2", parent: "n3", label: "mid" },
                    { _id: "n3", parent: null, label: "root" },
                ]);
                const batch = [];
                for (let i = 0; i < 2200; i++) {
                    batch.push({
                        _id: i,
                        title: i === 7 ? "quantum lattice solver" : `record item ${i}`,
                        ownerId: i % 2 === 0 ? "o2" : "o1",
                        nodeId: i === 7 ? "n1" : "n3",
                        emb: i === 7 ? [1, 0, 0, 0] : [0, (i % 7) + 1, 1, 0],
                    });
                }
                docs.insertMany(batch);

                // Warm $search + $vectorSearch cache twice and verify exact invalidation on writes.
                const qText = [{ $search: { query: "quantum lattice", path: "title", limit: 5 } }];
                const qVec = [{ $vectorSearch: { path: "emb", queryVector: [1, 0, 0, 0], limit: 3 } }];
                const s1 = await docs.aggregate(qText);
                const s2 = await docs.aggregate(qText);
                a.expect(s1.length).toBe(1);
                a.expect(s1[0]._id).toBe(7);
                a.expect(s2[0]._id).toBe(7);

                const v1 = await docs.aggregate(qVec);
                const v2 = await docs.aggregate(qVec);
                a.expect(v1[0]._id).toBe(7);
                a.expect(v2[0]._id).toBe(7);

                // Mutate doc 2200 -> invalidates version-keyed cache immediately.
                docs.insertOne({
                    _id: 2200,
                    title: "quantum lattice engine",
                    ownerId: "o1",
                    nodeId: "n1",
                    emb: [1, 0, 0, 0],
                });
                const s3 = await docs.aggregate(qText);
                a.expect(s3.length).toBe(2);
                docs.updateOne({ _id: 2200 }, { $set: { title: "unrelated doc" } });
                const s4 = await docs.aggregate(qText);
                a.expect(s4.length).toBe(1);
                docs.deleteOne({ _id: 2200 });
                const v3 = await docs.aggregate(qVec);
                a.expect(v3[0]._id).toBe(7);

                // Filtered $vectorSearch over cached matrix + $regex.
                const vf = await docs.aggregate([
                    {
                        $vectorSearch: {
                            path: "emb",
                            queryVector: [1, 0, 0, 0],
                            limit: 3,
                            filter: { title: { $regex: /record/ } },
                        },
                    },
                ]);
                a.expect(vf.length).toBe(3);
                a.expect(vf.every((d) => d._id !== 7)).toBe(true);

                // Concurrent Promise.all combining $rankFusion + $lookup + $graphLookup + $search + $vectorSearch.
                const comboPipe = [
                    {
                        $rankFusion: {
                            input: {
                                pipelines: {
                                    vec: [{ $vectorSearch: { path: "emb", queryVector: [1, 0, 0, 0], limit: 5 } }],
                                    txt: [{ $search: { query: "quantum lattice", path: "title", limit: 5 } }],
                                },
                            },
                            scoreDetails: true,
                        },
                    },
                    { $lookup: { from: "owners", localField: "ownerId", foreignField: "_id", as: "owner" } },
                    {
                        $graphLookup: {
                            from: "nodes",
                            startWith: "$nodeId",
                            connectFromField: "parent",
                            connectToField: "_id",
                            as: "ancestors",
                            depthField: "hop",
                        },
                    },
                    { $limit: 1 },
                ];
                const [c1, c2, s5, v4] = await Promise.all([
                    docs.aggregate(comboPipe),
                    docs.aggregate(comboPipe),
                    docs.aggregate(qText),
                    docs.aggregate(qVec),
                ]);
                for (const c of [c1, c2]) {
                    a.expect(c.length).toBe(1);
                    a.expect(c[0]._id).toBe(7);
                    a.expect(c[0].owner[0].team).toBe("alpha");
                    a.expect(idsOf(c[0].ancestors)).toEqual(["n1", "n2", "n3"]);
                }
                a.expect(s5[0]._id).toBe(7);
                a.expect(v4[0]._id).toBe(7);

                // Persist and reload round-trip.
                await db.persist(path, { fsync: false });
                const db2 = await Database.load({ path });
                try {
                    const reloaded = await db2.collection("docs").aggregate(comboPipe);
                    a.expect(reloaded.length).toBe(1);
                    a.expect(reloaded[0]._id).toBe(7);
                    a.expect(reloaded[0].owner[0].team).toBe("alpha");
                    a.expect(idsOf(reloaded[0].ancestors)).toEqual(["n1", "n2", "n3"]);
                } finally {
                    db2.close();
                }

                // Dropping collection clears cache cleanly.
                a.expect(docs.drop()).toBe(true);
            } finally {
                db.close();
                try {
                    removeAll(dir);
                } catch {}
            }
        });
    });
});

m.run();

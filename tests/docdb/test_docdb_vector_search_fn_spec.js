// covers: contract dyna:docdb.Collection.aggregate -- $vectorSearch (metrics, filter, extremes, errors)
import { Database, DocDBError } from "dyna:docdb";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:docdb-vector-search");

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

m.cls("Collection", (c) => {
    c.fn("aggregate_vectorSearch", (t) => {
        t.it("ranks cosine, euclidean, dotProduct, filter, $regex, extremes, and trailing stages", async (a) => {
            const db = new Database({ name: "vec_test" });
            try {
                const col = db.collection("docs");
                col.insertMany([
                    { _id: 1, title: "exact match", cat: "a", meta: { emb: [1, 0, 0] }, emb: [1, 0, 0] },
                    { _id: 2, title: "close item", cat: "b", emb: [0.9, 0.1, 0] },
                    { _id: 3, title: "ortho one", cat: "a", emb: [0, 1, 0] },
                    { _id: 4, title: "opp dir", cat: "a", emb: [-1, 0, 0] },
                    { _id: 5, title: "big exact", cat: "b", emb: [10, 0, 0] },
                    { _id: 6, title: "zero vec", cat: "a", emb: [0, 0, 0] },
                    { _id: 7, title: "bad dim", cat: "a", emb: [1, 0] },
                    { _id: 8, title: "bad type", cat: "a", emb: [1, "x", 0] },
                    { _id: 9, title: "missing", cat: "a" },
                    { _id: 10, title: "nan vec", cat: "a", emb: [NaN, 0, 0] },
                    { _id: 11, title: "tiny vec", cat: "c", emb: [1e-200, 0, 0] },
                    { _id: 12, title: "huge vec", cat: "c", emb: [1e200, 0, 0] },
                ]);

                const cos = await col.aggregate([
                    { $vectorSearch: { path: "emb", queryVector: [1, 0, 0], limit: 4 } },
                ]);
                a.expect(cos.map((d) => d._id)).toEqual([1, 5, 11, 12]);
                a.expect(cos[0]._searchScore >= 0.0 && cos[0]._searchScore <= 1.0).toBe(true);
                a.expect(Math.abs(cos[0]._searchScore - 1.0) < 1e-12).toBe(true);

                // Extreme subnormal & huge query vectors must not underflow/overflow
                const tiny = await col.aggregate([
                    { $vectorSearch: { path: "emb", queryVector: [1e-200, 0, 0], limit: 2, filter: { cat: "c" } } },
                ]);
                a.expect(tiny.map((d) => d._id)).toEqual([11, 12]);
                a.expect(Math.abs(tiny[0]._searchScore - 1.0) < 1e-12).toBe(true);

                const huge = await col.aggregate([
                    { $vectorSearch: { path: "emb", queryVector: [1e200, 0, 0], limit: 2, filter: { cat: "c" } } },
                ]);
                a.expect(huge.map((d) => d._id)).toEqual([11, 12]);
                a.expect(Math.abs(huge[0]._searchScore - 1.0) < 1e-12).toBe(true);

                const flt = await col.aggregate([
                    {
                        $vectorSearch: {
                            path: "emb",
                            queryVector: [1, 0, 0],
                            limit: 3,
                            filter: { cat: "a" },
                            scoreField: "sim",
                            numCandidates: 10,
                            exact: true,
                        },
                    },
                    { $project: { _id: 1, sim: 1 } },
                ]);
                a.expect(flt.map((d) => d._id)).toEqual([1, 3, 4]);
                a.expect(Math.abs(flt[0].sim - 1.0) < 1e-12).toBe(true);
                a.expect(Math.abs(flt[2].sim - 0.0) < 1e-12).toBe(true);

                // Nested dotted path & $regex pre-filter on JS thread
                const nested = await col.aggregate([
                    {
                        $vectorSearch: {
                            path: "meta.emb",
                            queryVector: [1, 0, 0],
                            limit: 5,
                            filter: { title: { $regex: "^exact" } },
                        },
                    },
                ]);
                a.expect(nested.map((d) => d._id)).toEqual([1]);

                const l2 = await col.aggregate([
                    { $vectorSearch: { path: "emb", queryVector: [1, 0, 0], limit: 3, metric: "euclidean" } },
                ]);
                a.expect(l2.map((d) => d._id)).toEqual([1, 2, 6]);
                a.expect(Math.abs(l2[0]._searchScore - 1.0) < 1e-12).toBe(true);

                const dot = await col.aggregate([
                    { $vectorSearch: { path: "emb", queryVector: [1, 0, 0], limit: 3, metric: "dotProduct" } },
                ]);
                a.expect(dot.map((d) => d._id)).toEqual([12, 5, 1]);
                a.expect(dot[1]._searchScore).toBe(10);

                const post = await col.aggregate([
                    { $vectorSearch: { path: "emb", queryVector: [1, 0, 0], limit: 6 } },
                    { $match: { _searchScore: { $gt: 0.9 } } },
                    { $group: { _id: "$cat", n: { $count: {} } } },
                    { $sort: { _id: 1 } },
                ]);
                a.expect(post).toEqual([{ _id: "a", n: 1 }, { _id: "b", n: 2 }, { _id: "c", n: 2 }]);
            } finally {
                db.close();
            }
        });

        t.it("runs offloaded on >2048 docs and validates options strictly with error codes", async (a) => {
            const db = new Database({ name: "vec_err" });
            try {
                const big = db.collection("big");
                const docs = [];
                for (let i = 0; i < 2500; i++) {
                    docs.push({ _id: i, emb: [Math.cos(i * 0.01), Math.sin(i * 0.01)] });
                }
                big.insertMany(docs);
                const top = await big.aggregate([
                    { $vectorSearch: { path: "emb", queryVector: [1, 0], limit: 3 } },
                ]);
                a.expect(top[0]._id).toBe(0);
                a.expect(Math.abs(top[0]._searchScore - 1.0) < 1e-12).toBe(true);

                const col = db.collection("empty");
                const res = await col.aggregate([
                    { $vectorSearch: { path: "emb", queryVector: [1, 0], limit: 5 } },
                ]);
                a.expect(res).toEqual([]);

                const bad = (spec) => () => col.aggregate([{ $vectorSearch: spec }]);
                await expectErrAsync(a, bad({ path: "emb", queryVector: [], limit: 5 }), 2);
                await expectErrAsync(a, bad({ path: "emb", queryVector: [0, 0], limit: 5 }), 2);
                await expectErrAsync(a, bad({ path: "emb", queryVector: [NaN, 1], limit: 5 }), 2);
                await expectErrAsync(a, bad({ path: "emb", queryVector: [Infinity, 0], limit: 5 }), 2);
                await expectErrAsync(a, bad({ path: "emb", queryVector: [1, 0], limit: 0 }), 2);
                await expectErrAsync(a, bad({ path: "emb", queryVector: [1, 0], limit: 5, numCandidates: 2 }), 2);
                await expectErrAsync(a, bad({ path: "emb", queryVector: [1, 0], limit: 5, metric: "bad" }), 2);
                await expectErrAsync(a, bad({ path: "emb", queryVector: [1, 0], limit: 5, bogus: true }), 72);
                await expectErrAsync(a, bad({ path: "emb", queryVector: [1, 0], limit: 5, scoreField: "a.b" }), 2);
                await expectErrAsync(a, bad({ path: "emb", queryVector: [1, 0], limit: 5, scoreField: "$x" }), 2);
                await expectErrAsync(a, bad({ path: "emb", queryVector: [1, 0], limit: 5, scoreField: "_id" }), 2);
                await expectErrAsync(a, () => col.aggregate([
                    { $match: {} },
                    { $vectorSearch: { path: "emb", queryVector: [1, 0], limit: 2 } },
                ]), 40324);
            } finally {
                db.close();
            }
        });
    });
});

m.run();

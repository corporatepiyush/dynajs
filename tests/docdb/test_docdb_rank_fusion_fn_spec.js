// covers: contract dyna:docdb.Collection.aggregate -- $rankFusion hybrid search over $vectorSearch + $search
import { Database, DocDBError } from "dyna:docdb";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:docdb-rank-fusion");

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
    c.fn("aggregate_rankFusion", (t) => {
        t.it("fuses $vectorSearch and $search with weights, k, scoreDetails, and $skip/$limit", async (a) => {
            const db = new Database({ name: "rrf_test" });
            try {
                const col = db.collection("items");
                col.insertMany([
                    { _id: 1, text: "wireless headphones noise canceling", emb: [1, 0, 0] },
                    { _id: 2, text: "studio headphones cable", emb: [0.95, 0.1, 0] },
                    { _id: 3, text: "wireless noise canceling earbuds", emb: [0.1, 0.9, 0] },
                    { _id: 4, text: "kitchen blender", emb: [0, 0, 1] },
                ]);

                const fused = await col.aggregate([
                    {
                        $rankFusion: {
                            input: {
                                pipelines: {
                                    vec: [{ $vectorSearch: { path: "emb", queryVector: [1, 0, 0], limit: 3 } }],
                                    txt: [
                                        { $search: { text: { query: "wireless noise", path: "text" } } },
                                        { $limit: 3 },
                                    ],
                                },
                            },
                            combination: { weights: { vec: 1.5, txt: 1.0 } },
                            k: 60,
                            scoreDetails: true,
                        },
                    },
                    { $limit: 3 },
                ]);
                a.expect(fused.length).toBe(3);
                a.expect(fused[0]._id).toBe(1);
                a.expect(Math.abs(fused[0]._searchScore - (1.5 / 61 + 1.0 / 61)) < 1e-12).toBe(true);
                a.expect(fused[0].scoreDetails.details.length).toBe(2);
                a.expect(Math.abs(fused[0].scoreDetails.value - fused[0]._searchScore) < 1e-12).toBe(true);
                a.expect(fused[1]._id).toBe(3);
                a.expect(fused[2]._id).toBe(2);

                // Heavy text weight promotes doc 3 above doc 2; test default k=60
                const txtHeavy = await col.aggregate([
                    {
                        $rankFusion: {
                            input: {
                                pipelines: {
                                    vec: [{ $vectorSearch: { path: "emb", queryVector: [1, 0, 0], limit: 3 } }],
                                    txt: [{ $search: { query: "wireless noise", path: "text" } }],
                                },
                            },
                            combination: { weights: { vec: 0.2, txt: 5.0 } },
                        },
                    },
                ]);
                a.expect(txtHeavy[0]._id).toBe(1);
                a.expect(txtHeavy[1]._id).toBe(3);
                a.expect(txtHeavy[2]._id).toBe(2);

                // $skip >= nhits inside sub-pipeline yields empty branch cleanly
                const skipped = await col.aggregate([
                    {
                        $rankFusion: {
                            input: {
                                pipelines: {
                                    vec: [
                                        { $vectorSearch: { path: "emb", queryVector: [1, 0, 0], limit: 2 } },
                                        { $skip: 10 },
                                    ],
                                    txt: [{ $search: { query: "wireless noise", path: "text" } }],
                                },
                            },
                            scoreDetails: true,
                        },
                    },
                ]);
                a.expect(skipped.length).toBe(2);
                a.expect(skipped[0].scoreDetails.details.length).toBe(1);
            } finally {
                db.close();
            }
        });

        t.it("validates options strictly including scoreField collision", async (a) => {
            const db = new Database({ name: "rrf_err" });
            try {
                const col = db.collection("empty");
                const bad = (spec) => () => col.aggregate([{ $rankFusion: spec }]);
                await expectErrAsync(a, bad({ input: { pipelines: {} } }), 2);
                await expectErrAsync(a, bad({ input: { pipelines: { a: [{ $match: { x: 1 } }] } } }), 2);
                await expectErrAsync(a, bad({
                    input: { pipelines: { a: [{ $vectorSearch: { path: "e", queryVector: [1], limit: 2 } }] } },
                    combination: { weights: { unknown: 1 } },
                }), 2);
                await expectErrAsync(a, bad({
                    input: { pipelines: { a: [{ $vectorSearch: { path: "e", queryVector: [1], limit: 2 } }] } },
                    combination: { weights: { a: -1 } },
                }), 2);
                await expectErrAsync(a, bad({
                    input: { pipelines: { a: [{ $vectorSearch: { path: "e", queryVector: [1], limit: 2 } }] } },
                    k: 0,
                }), 2);
                await expectErrAsync(a, bad({
                    input: { pipelines: { a: [{ $vectorSearch: { path: "e", queryVector: [1], limit: 2 } }] } },
                    scoreField: "scoreDetails",
                    scoreDetails: true,
                }), 2);
                await expectErrAsync(a, bad({
                    input: { pipelines: { a: [{ $vectorSearch: { path: "e", queryVector: [1], limit: 2 } }] } },
                    bogus: 1,
                }), 72);
            } finally {
                db.close();
            }
        });
    });
});

m.run();

// covers: contract dyna:docdb.Collection.aggregate -- $search stage (BM25 Block-Max WAND, O(N) build, errors)
import { Database, DocDBError } from "dyna:docdb";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:docdb-search");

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
    c.fn("aggregate_search", (t) => {
        t.it("runs BM25 search via text form, shorthand, multi-path, nested path, and arrays", async (a) => {
            const db = new Database({ name: "fts_test" });
            try {
                const col = db.collection("articles");
                col.insertMany([
                    {
                        _id: 1,
                        title: "Fast C database engine",
                        body: "SIMD storage and query engine",
                        tags: ["db", "c"],
                        meta: { note: "alpha needle" },
                    },
                    { _id: 2, title: "JS runtime guide", body: "Async event loop and modules", tags: ["js"] },
                    {
                        _id: 3,
                        title: "Vector search engine",
                        body: "Database embeddings with HNSW",
                        tags: ["vector", "db"],
                    },
                    { _id: 4, title: "Cooking pasta", body: "Boil water and add salt", tags: ["food"] },
                    { _id: 5, body: "No title field here" },
                ]);

                const r1 = await col.aggregate([
                    { $search: { text: { query: "database engine", path: ["title", "body"] }, limit: 5 } },
                ]);
                a.expect(r1.length).toBe(2);
                a.expect(r1[0]._id).toBe(1);
                a.expect(r1[0]._searchScore > r1[1]._searchScore).toBe(true);

                const rAnd = await col.aggregate([
                    { $search: { query: "database engine", path: ["title", "body"], defaultOperator: "and" } },
                ]);
                a.expect(rAnd.map((d) => d._id)).toEqual([1, 3]);

                const rTag = await col.aggregate([
                    { $search: { text: { query: "vector", path: "tags" }, scoreField: "bm25" } },
                    { $project: { _id: 1, bm25: 1 } },
                ]);
                a.expect(rTag.length).toBe(1);
                a.expect(rTag[0]._id).toBe(3);
                a.expect(rTag[0].bm25 > 0).toBe(true);

                const rNest = await col.aggregate([
                    { $search: { query: "needle", path: "meta.note" } },
                ]);
                a.expect(rNest.map((d) => d._id)).toEqual([1]);

                const rNone = await col.aggregate([
                    { $search: { query: "nonexistenttermxyz", path: "body" } },
                ]);
                a.expect(rNone).toEqual([]);
            } finally {
                db.close();
            }
        });

        t.it("builds O(N) segment on >2500 docs and validates options strictly with error codes", async (a) => {
            const db = new Database({ name: "fts_err" });
            try {
                const big = db.collection("big");
                const docs = [];
                for (let i = 0; i < 2500; i++) {
                    docs.push({ _id: i, body: i === 1234 ? "uniquequantumneedle doc" : `filler item ${i}` });
                }
                big.insertMany(docs);
                const hit = await big.aggregate([
                    { $search: { query: "uniquequantumneedle", path: "body", limit: 5 } },
                ]);
                a.expect(hit.map((d) => d._id)).toEqual([1234]);

                const col = db.collection("empty");
                const res = await col.aggregate([{ $search: { query: "hello", path: "body" } }]);
                a.expect(res).toEqual([]);

                const bad = (spec) => () => col.aggregate([{ $search: spec }]);
                await expectErrAsync(a, bad({ query: "", path: "body" }), 2);
                await expectErrAsync(a, bad({ query: "a\0b", path: "body" }), 2);
                await expectErrAsync(a, bad({ query: "hi", path: "id" }), 2);
                await expectErrAsync(a, bad({ query: "hi", path: [] }), 2);
                await expectErrAsync(a, bad({ query: "hi", path: ["a", "a"] }), 2);
                await expectErrAsync(a, bad({ query: "hi", path: "a", defaultOperator: "xor" }), 2);
                await expectErrAsync(a, bad({ query: "hi", path: "a", limit: 0 }), 2);
                await expectErrAsync(a, bad({ query: "hi", path: "a", bogus: 1 }), 72);
                await expectErrAsync(a, bad({ text: { query: "hi", path: "a", extra: 1 } }), 72);
                await expectErrAsync(a, bad({ text: { query: "hi", path: "a" }, query: "dup" }), 2);
            } finally {
                db.close();
            }
        });
    });
});

m.run();

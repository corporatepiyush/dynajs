// covers: contract dyna:docdb.Collection.aggregate -- T2/T2.5 DoD parallel ops, compound distinct, ESR, and per-field cache invalidation
import { Database } from "dyna:docdb";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:docdb-dod-t2");

m.cls("Collection", (c) => {
    c.fn("distinct_compound_null_missing", (t) => {
        t.it("preserves null and undefined after non-null and missing keys on compound indexes", (a) => {
            const db = new Database({ name: "t2_distinct" });
            try {
                const c1 = db.collection("c1");
                c1.createIndex({ a: 1, b: 1 });
                c1.insertMany([
                    { _id: 1, a: 1, b: 1 },
                    { _id: 2, b: 2 },
                    { _id: 3, a: null, b: 2 },
                ]);
                const d1 = c1.distinct("a");
                a.expect(d1.length).toBe(2);
                a.expect(d1.includes(1)).toBe(true);
                a.expect(d1.includes(null)).toBe(true);

                const c2 = db.collection("c2");
                c2.createIndex({ a: 1, b: 1 });
                c2.insertMany([
                    { _id: 1, b: 1 },
                    { _id: 2, b: 2 },
                    { _id: 3, a: null, b: 2 },
                ]);
                const d2 = c2.distinct("a");
                a.expect(d2.length).toBe(1);
                a.expect(d2[0]).toBe(null);

                const c3 = db.collection("c3");
                c3.createIndex({ a: -1, b: 1 });
                c3.insertMany([
                    { _id: 1, a: "x", b: 1 },
                    { _id: 2, a: "x", b: 2 },
                    { _id: 3, b: 3 },
                    { _id: 4, a: null, b: 3 },
                    { _id: 5, a: "y", b: 1 },
                    { _id: 6, a: 1, b: 1 },
                    { _id: 7, a: 1.0, b: 2 },
                    { _id: 8, a: NaN, b: 1 },
                    { _id: 9, a: undefined, b: 4 },
                ]);
                const d3 = c3.distinct("a");
                a.expect(d3.length).toBe(5);
                a.expect(d3.includes("x")).toBe(true);
                a.expect(d3.includes("y")).toBe(true);
                a.expect(d3.includes(null)).toBe(true);
                a.expect(d3.includes(1)).toBe(true);
                a.expect(d3.some((v) => Number.isNaN(v))).toBe(true);

                const c4 = db.collection("c4");
                c4.createIndex({ a: 1, b: 1 });
                c4.insertMany([
                    { _id: 1, a: [1, 2], b: 1 },
                    { _id: 2, a: [2, 3], b: 2 },
                    { _id: 3, a: null, b: 1 },
                ]);
                const d4 = c4.distinct("a");
                a.expect(d4.length).toBe(4);
                a.expect(d4.includes(1)).toBe(true);
                a.expect(d4.includes(2)).toBe(true);
                a.expect(d4.includes(3)).toBe(true);
                a.expect(d4.includes(null)).toBe(true);
            } finally {
                db.close();
            }
        });
    });

    c.fn("aggregate_parallel_group", (t) => {
        t.it("matches NaN and Infinity semantics in parallel $group $sum/$avg/$stdDev* and handles 2D compound/$bucket", async (a) => {
            const db = new Database({ name: "t2_par_group" });
            try {
                const col = db.collection("c");
                const docs = [];
                const refSum = [0, 0, 0, 0];
                const refCnt = [0, 0, 0, 0];
                const refBkt = [0, 0, 0, 0];
                for (let i = 0; i < 20000; i++) {
                    const g = i & 3;
                    const r = (i >> 2) & 1;
                    const x = (i * 17) % 1000;
                    refSum[g] += x;
                    refCnt[g]++;
                    refBkt[Math.floor(x / 250)]++;
                    let v = (i % 100) + 1;
                    if (i === 500) v = NaN;
                    let infv = (i % 50) + 1;
                    if (i === 100) infv = 1e308;
                    if (i === 15000) infv = -1e308;
                    let sm = 1;
                    if (g === 1 && i === 1) sm = Infinity;
                    if (g === 2 && i === 2) sm = -Infinity;
                    if (g === 3 && (i === 3 || i === 15003)) sm = 1e308;
                    if (g === 0 && (i === 4 || i === 15004)) sm = i === 4 ? Infinity : -Infinity;
                    docs.push({ _id: i, g, r, v, infv, sm, x });
                }
                col.insertMany(docs);
                const res = await col.aggregate([
                    {
                        $group: {
                            _id: "$g",
                            sdNanPop: { $stdDevPop: "$v" },
                            sdNanSamp: { $stdDevSamp: "$v" },
                            sdInfPop: { $stdDevPop: "$infv" },
                            smSum: { $sum: "$sm" },
                            smAvg: { $avg: "$sm" },
                            sumX: { $sum: "$x" },
                            avgX: { $avg: "$x" },
                            minX: { $min: "$x" },
                            maxX: { $max: "$x" },
                            firstId: { $first: "$_id" },
                            lastId: { $last: "$_id" },
                        },
                    },
                    { $sort: { _id: 1 } },
                ]);
                a.expect(res.length).toBe(4);
                a.expect(Number.isNaN(res[0].sdNanPop)).toBe(true);
                a.expect(Number.isNaN(res[0].sdNanSamp)).toBe(true);
                a.expect(res[0].sdInfPop).toBe(Infinity);
                a.expect(Number.isNaN(res[0].smSum)).toBe(true);
                a.expect(res[1].smSum).toBe(Infinity);
                a.expect(res[1].smAvg).toBe(Infinity);
                a.expect(res[2].smSum).toBe(-Infinity);
                a.expect(res[2].smAvg).toBe(-Infinity);
                a.expect(res[3].smSum).toBe(Infinity);
                a.expect(res[3].smAvg).toBe(Infinity);
                for (let g = 0; g < 4; g++) {
                    a.expect(res[g].sumX).toBe(refSum[g]);
                    a.expect(res[g].avgX).toBe(refSum[g] / refCnt[g]);
                    a.expect(res[g].firstId).toBe(g);
                    a.expect(res[g].lastId).toBe(19996 + g);
                    a.expect(res[g].minX).toBe(g);
                    a.expect(res[g].maxX).toBe(996 + g);
                }

                const cmp = await col.aggregate([
                    { $group: { _id: { g: "$g", r: "$r" }, n: { $count: {} }, s: { $sum: "$x" } } },
                    { $sort: { "_id.g": 1, "_id.r": 1 } },
                ]);
                a.expect(cmp.length).toBe(8);
                for (let k = 0; k < 8; k++)
                    a.expect(cmp[k].n).toBe(2500);

                const bkt = await col.aggregate([
                    {
                        $bucket: {
                            groupBy: "$x",
                            boundaries: [0, 250, 500, 750, 1000],
                            default: "other",
                            output: { n: { $sum: 1 } },
                        },
                    },
                    { $sort: { _id: 1 } },
                ]);
                a.expect(bkt.length).toBe(4);
                for (let k = 0; k < 4; k++)
                    a.expect(bkt[k].n).toBe(refBkt[k]);
            } finally {
                db.close();
            }
        });
    });

    c.fn("find_esr_compound_sort", (t) => {
        t.it("avoids blocking sort on equality prefix + sort + limit, reverse walk, skip, and single-field index", (a) => {
            const db = new Database({ name: "t2_esr" });
            try {
                const col = db.collection("c");
                const ref = db.collection("ref");
                const docs = [];
                for (let i = 0; i < 2000; i++) {
                    docs.push({
                        _id: i,
                        region: ["us-east", "us-west", "eu-west", "ap-south"][i & 3],
                        price: ((i * 19) % 500) + 1.5,
                        tier: i % 5,
                    });
                }
                col.insertMany(docs);
                ref.insertMany(docs);
                col.createIndex({ region: 1, price: -1, tier: 1 });
                col.createIndex({ price: 1 });

                const ex = col.explain({ region: "eu-west" }, { sort: { price: -1 }, skip: 5, limit: 10 });
                const wp = ex.queryPlanner.winningPlan;
                a.expect(wp.stage).toBe("FETCH");
                a.expect(wp.inputStage.stage).toBe("IXSCAN");
                a.expect(ex.executionStats.totalDocsExamined <= 25).toBe(true);
                const got = col.find({ region: "eu-west" }, { sort: { price: -1 }, skip: 5, limit: 10 });
                const exp = ref.find({ region: "eu-west" }, { sort: { price: -1 }, skip: 5, limit: 10 });
                a.expect(got.length).toBe(10);
                a.expect(got.map((d) => d.price)).toEqual(exp.map((d) => d.price));

                const exRev = col.explain({ region: "eu-west" }, { sort: { price: 1, tier: -1 }, limit: 10 });
                a.expect(exRev.queryPlanner.winningPlan.stage).toBe("FETCH");
                const gotRev = col.find({ region: "eu-west" }, { sort: { price: 1, tier: -1 }, limit: 10 });
                const expRev = ref.find({ region: "eu-west" }, { sort: { price: 1, tier: -1 }, limit: 10 });
                a.expect(gotRev.map((d) => [d.price, d.tier])).toEqual(expRev.map((d) => [d.price, d.tier]));

                const ex1 = col.explain({ price: { $gt: 400 } }, { sort: { price: -1 }, limit: 10 });
                a.expect(ex1.queryPlanner.winningPlan.stage).toBe("FETCH");
                const got1 = col.find({ price: { $gt: 400 } }, { sort: { price: -1 }, limit: 10 });
                const exp1 = ref.find({ price: { $gt: 400 } }, { sort: { price: -1 }, limit: 10 });
                a.expect(got1.map((d) => d.price)).toEqual(exp1.map((d) => d.price));
            } finally {
                db.close();
            }
        });
    });

    c.fn("aggregate_parallel_search_cache_invalidation", (t) => {
        t.it("handles long ASCII tokens, UTF-8 boundaries, and updates across parallel $search and $vectorSearch", async (a) => {
            const db = new Database({ name: "t2_search_upd" });
            try {
                const col = db.collection("c");
                const long256 = "q".repeat(256);
                const long257 = "w".repeat(257);
                const long4096 = "z".repeat(4096);
                const docs = [];
                for (let i = 0; i < 17000; i++) {
                    let title = "common alpha item";
                    let body = "beta gamma delta";
                    if (i === 123) {
                        title = "Zephyr Quantum Engine";
                        body = "hypercube token lattice";
                    } else if (i === 124) {
                        title = `${long256} ${long257} ${long4096}`;
                        body = `${"a".repeat(258)}UPPER ${"b".repeat(255)}\u00e9caf\u00e9`;
                    }
                    docs.push({
                        _id: i,
                        title,
                        body,
                        price: i,
                        emb: [i === 77 ? 1 : 0, i === 77 ? 0 : 1, 0, 0],
                    });
                }
                col.insertMany(docs);

                const r1 = await col.aggregate([{ $search: { query: "zephyr hypercube", path: ["title", "body"], defaultOperator: "and", limit: 5 } }]);
                a.expect(r1.length).toBe(1);
                a.expect(r1[0]._id).toBe(123);

                const rLong = await col.aggregate([{ $search: { query: "z".repeat(256), path: ["title"], limit: 5 } }]);
                a.expect(rLong.length).toBe(1);
                a.expect(rLong[0]._id).toBe(124);

                const rUpper = await col.aggregate([{ $search: { query: "a".repeat(256), path: ["body"], limit: 5 } }]);
                a.expect(rUpper.length).toBe(1);
                a.expect(rUpper[0]._id).toBe(124);

                const v1 = await col.aggregate([{ $vectorSearch: { path: "emb", queryVector: [1, 0, 0, 0], metric: "cosine", limit: 3 } }]);
                a.expect(v1[0]._id).toBe(77);

                col.updateOne({ _id: 123 }, { $set: { price: 99999 } });
                col.updateOne({ _id: 77 }, { $set: { price: 88888 } });

                const r2 = await col.aggregate([{ $search: { query: "zephyr hypercube", path: ["title", "body"], defaultOperator: "and", limit: 5 } }]);
                a.expect(r2.length).toBe(1);
                a.expect(r2[0]._id).toBe(123);
                a.expect(r2[0].price).toBe(99999);

                const v2 = await col.aggregate([{ $vectorSearch: { path: "emb", queryVector: [1, 0, 0, 0], metric: "cosine", limit: 3 } }]);
                a.expect(v2[0]._id).toBe(77);
                a.expect(v2[0].price).toBe(88888);

                col.updateOne({ _id: 123 }, { $set: { title: "replaced plain text" } });
                const r3 = await col.aggregate([{ $search: { query: "zephyr", path: ["title", "body"], limit: 5 } }]);
                a.expect(r3.length).toBe(0);

                col.updateOne({ _id: 77 }, { $set: { emb: [0, 1, 0, 0] } });
                col.updateOne({ _id: 5555 }, { $set: { emb: [1, 0, 0, 0] } });
                const v3 = await col.aggregate([{ $vectorSearch: { path: "emb", queryVector: [1, 0, 0, 0], metric: "cosine", limit: 1 } }]);
                a.expect(v3[0]._id).toBe(5555);

                col.deleteOne({ _id: 5555 });
                col.insertOne({ _id: 20001, title: "brandnew sentinel", body: "ok", price: 1, emb: [1, 0, 0, 0] });
                const v4 = await col.aggregate([{ $vectorSearch: { path: "emb", queryVector: [1, 0, 0, 0], metric: "cosine", limit: 1 } }]);
                a.expect(v4[0]._id).toBe(20001);
                const r4 = await col.aggregate([{ $search: { query: "brandnew", path: ["title"], limit: 5 } }]);
                a.expect(r4.length).toBe(1);
                a.expect(r4[0]._id).toBe(20001);

                col.replaceOne({ _id: 20001 }, { _id: 20001, title: null, body: "ok", price: 2, emb: [0, 1, 0, 0] });
                const r5 = await col.aggregate([{ $search: { query: "brandnew", path: ["title"], limit: 5 } }]);
                a.expect(r5.length).toBe(0);
            } finally {
                db.close();
            }
        });
    });

    c.fn("aggregate_parallel_match", (t) => {
        t.it("preserves exact order and IDs for parallel $match over 35000 docs and gates regex", async (a) => {
            const db = new Database({ name: "t2_par_match" });
            try {
                const col = db.collection("c");
                const docs = [];
                const expectedIds = [];
                for (let i = 0; i < 35000; i++) {
                    const keep = (i % 7) === 0;
                    docs.push({ _id: i, keep, v: i, s: keep ? `hit-${i}` : "miss" });
                    if (keep && i >= 70)
                        expectedIds.push(i);
                }
                col.insertMany(docs);
                const res = await col.aggregate([
                    { $limit: 35000 },
                    { $match: { keep: true, v: { $gte: 70 } } },
                ]);
                a.expect(res.map((d) => d._id)).toEqual(expectedIds);

                const resRe = await col.aggregate([
                    { $limit: 35000 },
                    { $match: { s: /^hit-70$/ } },
                ]);
                a.expect(resRe.map((d) => d._id)).toEqual([70]);
            } finally {
                db.close();
            }
        });
    });
});

m.run();

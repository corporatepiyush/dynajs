// covers: contract dyna:docdb.Database.persist -- roundtrip persistence & composition of all search + expr + agg ops
import { Database } from "dyna:docdb";
import { makeTempDir, removeAll } from "dyna:file";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:docdb-persist-compose");

m.cls("Database", (c) => {
    c.fn("persist_and_compose", (t) => {
        t.it("preserves vectors, text, sets, bigints, and identical composed query results", async (a) => {
            const dir = makeTempDir("dyna-docdb-ps-");
            const snap = `${dir}/full.dynadoc`;
            const vecPipe = [
                { $vectorSearch: { path: "emb", queryVector: [1, 0, 0], limit: 3, metric: "cosine" } },
                { $project: { _id: 1, s: "$_searchScore", fl: { $bitAnd: ["$flags", 0x0f] } } },
            ];
            const ftsPipe = [
                { $search: { text: { query: "vector database", path: ["title", "body"] }, limit: 3 } },
                {
                    $project: {
                        _id: 1,
                        s: "$_searchScore",
                        lbl: {
                            $replaceAll: {
                                input: { $ltrim: { $rtrim: "$raw" } },
                                find: "foo",
                                replacement: "bar",
                            },
                        },
                    },
                },
            ];
            const comboPipe = [
                {
                    $rankFusion: {
                        input: {
                            pipelines: {
                                vec: [{ $vectorSearch: { path: "emb", queryVector: [1, 0, 0], limit: 4 } }],
                                txt: [{ $search: { query: "vector database", path: ["title", "body"], limit: 4 } }],
                            },
                        },
                        combination: { weights: { vec: 1.5, txt: 1.0 } },
                        scoreDetails: true,
                    },
                },
                {
                    $project: {
                        grp: 1,
                        score: { $add: ["$_searchScore", { $ln: "$x" }, { $trunc: ["$y", 1] }] },
                        shared: { $setIntersection: ["$a", "$b", "$c"] },
                        union: { $setUnion: ["$a", "$b"] },
                        diff: { $setDifference: ["$a", "$b"] },
                        eq: { $setEquals: ["$a", "$a2"] },
                        sub: { $setIsSubset: ["$sub", "$a"] },
                        rev: { $reverseArray: "$a" },
                        idx: { $indexOfArray: ["$a", 2] },
                        rng: { $range: [0, 4] },
                        allT: { $allElementsTrue: "$a" },
                        anyT: { $anyElementTrue: "$a" },
                        obj: { $arrayToObject: "$kvs" },
                        cmp: { $strcasecmp: ["$k1", "$k2"] },
                        replaced: { $replaceOne: { input: "$raw", find: "foo", replacement: "baz" } },
                        bits: { $bitXor: [{ $bitOr: ["$flags", 1] }, { $bitNot: 0 }] },
                        bigOut: { $trunc: ["$big", -1] },
                    },
                },
                {
                    $group: {
                        _id: "$grp",
                        pop: { $stdDevPop: "$score" },
                        samp: { $stdDevSamp: "$score" },
                        n: { $count: {} },
                        firstObj: { $first: "$obj" },
                        firstShared: { $first: "$shared" },
                        firstBig: { $first: "$bigOut" },
                    },
                },
                { $sort: { _id: 1 } },
            ];

            let beforeVec, beforeFts, beforeCombo;
            let db = new Database({ name: "persist_compose" });
            try {
                const col = db.collection("items");
                col.insertMany([
                    {
                        _id: 1,
                        grp: "g1",
                        title: "vector database guide",
                        body: "hybrid search with embeddings",
                        emb: [1, 0, 0],
                        x: Math.E,
                        y: 12.34,
                        flags: 0b10101,
                        big: 9007199254740993n,
                        raw: "  foo one foo  ",
                        k1: "AbC",
                        k2: "abc",
                        a: [1, 2, 3, 2],
                        a2: [3, 1.0, 2],
                        b: [2, 3, 4],
                        c: [3, 5],
                        sub: [1, 3],
                        kvs: [{ k: "p", v: 1 }, { k: "q", v: 2 }, { k: "p", v: 9 }],
                    },
                    {
                        _id: 2,
                        grp: "g1",
                        title: "database storage",
                        body: "fast binary format",
                        emb: [0.9, 0.2, 0],
                        x: Math.E * Math.E,
                        y: 5.67,
                        flags: 0b01110,
                        big: 9007199254740993n,
                        raw: "\tfoo two\n",
                        k1: "XYZ",
                        k2: "xyz",
                        a: [1, 2, 3],
                        a2: [1, 2, 3],
                        b: [2, 3, 4],
                        c: [3],
                        sub: [2],
                        kvs: [{ k: "p", v: 7 }],
                    },
                    {
                        _id: 3,
                        grp: "g2",
                        title: "vector math",
                        body: "cosine similarity",
                        emb: [0.2, 0.9, 0],
                        x: 10,
                        y: 1.99,
                        flags: 0b00111,
                        big: 9007199254740993n,
                        raw: "foo",
                        k1: "m",
                        k2: "M",
                        a: [1, 2, 3],
                        a2: [2, 3, 1],
                        b: [3, 4],
                        c: [3],
                        sub: [3],
                        kvs: [["r", 42]],
                    },
                ]);

                beforeVec = await col.aggregate(vecPipe);
                beforeFts = await col.aggregate(ftsPipe);
                beforeCombo = await col.aggregate(comboPipe);

                await db.persist(snap, { fsync: false });
                db.close();

                db = await Database.load({ path: snap });
                const col2 = db.collection("items");
                const afterVec = await col2.aggregate(vecPipe);
                const afterFts = await col2.aggregate(ftsPipe);
                const afterCombo = await col2.aggregate(comboPipe);

                a.expect(afterVec).toEqual(beforeVec);
                a.expect(afterFts).toEqual(beforeFts);
                a.expect(afterCombo).toEqual(beforeCombo);
                a.expect(afterVec[0]._id).toBe(1);
                a.expect(afterCombo[0].firstObj.p).toBe(9);
                a.expect(afterCombo[0].firstShared).toEqual([3]);
                a.expect(afterCombo[0].firstBig).toBe(9007199254740990);
                a.expect(afterCombo[0].n).toBe(2);
                a.expect(afterCombo[0].samp > 0).toBe(true);
                a.expect(afterCombo[1].samp).toBe(null);

                // Collection-level persist/load path too
                const snapCol = `${dir}/col.dynadoc`;
                await col2.persist(snapCol, { fsync: false });
                const db3 = await Database.load({ path: snapCol });
                try {
                    const col3 = db3.collection("items");
                    a.expect(await col3.aggregate(vecPipe)).toEqual(beforeVec);
                    a.expect(await col3.aggregate(ftsPipe)).toEqual(beforeFts);
                } finally {
                    db3.close();
                }

                // Cover >32 heap-growth, >16 kmap dedup, >2^53 exact int64, long strings, and non-ASCII FTS
                const edgeCol = db.collection("edge");
                const bigArr = Array.from({ length: 40 }, (_, i) => i);
                const kvs40 = Array.from({ length: 40 }, (_, i) => ({ k: `k${i === 39 ? 0 : i}`, v: i }));
                const longStr = "x".repeat(160);
                edgeCol.insertMany([
                    {
                        _id: 1,
                        title: "café vector search",
                        body: ["alpha", "beta", "gamma"],
                        arr40: bigArr,
                        kvs40,
                        s1: [18014398509481984n, longStr, "a\0b", NaN, 0],
                        s2: [18014398509481984.0, longStr, "a\0b", NaN, -0.0],
                        pat: "ab",
                        txt: "xxabxxab",
                        bigPat: "z".repeat(4200),
                    },
                ]);
                const er = await edgeCol.aggregate([
                    {
                        $project: {
                            rev: { $reverseArray: "$arr40" },
                            obj: { $arrayToObject: "$kvs40" },
                            eq: { $setEquals: ["$s1", "$s2"] },
                            dynRep: { $replaceAll: { input: "$txt", find: "$pat", replacement: "Y" } },
                            bigRep: { $replaceAll: { input: "hello", find: "$bigPat", replacement: "Q" } },
                            idxFar: { $indexOfArray: ["$arr40", 99, 50, 100] },
                        },
                    },
                ]);
                a.expect(er[0].rev.length).toBe(40);
                a.expect(er[0].rev[0]).toBe(39);
                a.expect(er[0].obj.k0).toBe(39);
                a.expect(er[0].eq).toBe(true);
                a.expect(er[0].dynRep).toBe("xxYxxY");
                a.expect(er[0].bigRep).toBe("hello");
                a.expect(er[0].idxFar).toBe(-1);

                const ftsUtf8 = await edgeCol.aggregate([
                    { $search: { query: "café alpha", path: ["title", "body"] } },
                ]);
                a.expect(ftsUtf8.map((d) => d._id)).toEqual([1]);
            } finally {
                if (!db.closed) db.close();
                removeAll(dir);
            }
        });
    });
});

m.run();

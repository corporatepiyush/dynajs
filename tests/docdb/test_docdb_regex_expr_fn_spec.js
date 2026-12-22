// covers: contract dyna:docdb.Collection.aggregate -- $regexMatch, $regexFind, $regexFindAll over libregexp
import { Database, DocDBError } from "dyna:docdb";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:docdb-regex-expr");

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
    c.fn("aggregate_regex", (t) => {
        t.it("supports $regexMatch, $regexFind, and $regexFindAll with captures, flags, and UTF-8", async (a) => {
            const db = new Database({ name: "regex_expr" });
            try {
                const col = db.collection("lines");
                col.insertMany([
                    { _id: 1, s: "user=Alice id=42 user=Bob id=99", pat: "id=(\\d+)" },
                    { _id: 2, s: "caf\u00e9 \u{1F600} code=AB-7", pat: "code=([A-Z]+)-(\\d+)" },
                    { _id: 3, s: "no match here", pat: "nomatch" },
                    { _id: 4, s: null },
                ]);

                const r = await col.aggregate([
                    { $sort: { _id: 1 } },
                    {
                        $project: {
                            _id: 1,
                            hasUser: { $regexMatch: { input: "$s", regex: "USER=alice", options: "i" } },
                            hasReLit: { $regexMatch: { input: "$s", regex: /ab-7/i } },
                            firstUser: { $regexFind: { input: "$s", regex: "user=([A-Za-z]+)(?:\\s+nope)?" } },
                            allIds: { $regexFindAll: { input: "$s", regex: "id=(\\d+)" } },
                            dynFind: { $regexFind: { input: "$s", regex: "$pat" } },
                            utf8Hit: { $regexFind: { input: "$s", regex: "code=([A-Z]+)-(\\d+)" } },
                        },
                    },
                ]);
                a.expect(r.length).toBe(4);
                a.expect(r[0].hasUser).toBe(true);
                a.expect(r[0].hasReLit).toBe(false);
                a.expect(r[0].firstUser).toEqual({ match: "user=Alice", idx: 0, captures: ["Alice"] });
                a.expect(r[0].allIds).toEqual([
                    { match: "id=42", idx: 11, captures: ["42"] },
                    { match: "id=99", idx: 26, captures: ["99"] },
                ]);
                a.expect(r[0].dynFind).toEqual({ match: "id=42", idx: 11, captures: ["42"] });
                // UTF-8 code-point index: "café " (5) + "😀 " (2) = 7.
                a.expect(r[1].hasReLit).toBe(true);
                a.expect(r[1].utf8Hit).toEqual({ match: "code=AB-7", idx: 7, captures: ["AB", "7"] });
                a.expect(r[1].dynFind).toEqual({ match: "code=AB-7", idx: 7, captures: ["AB", "7"] });
                // Missing / null input semantics match MongoDB.
                a.expect(r[2].hasUser).toBe(false);
                a.expect(r[2].firstUser).toBe(null);
                a.expect(r[2].allIds).toEqual([]);
                a.expect(r[3].hasUser).toBe(false);
                a.expect(r[3].firstUser).toBe(null);
                a.expect(r[3].allIds).toEqual([]);

                // Zero-length match terminates cleanly on ASCII and UTF-8.
                const z = await col.aggregate([
                    { $match: { _id: 2 } },
                    { $project: { _id: 0, m: { $regexFindAll: { input: "a\u{1F600}b", regex: "" } } } },
                ]);
                a.expect(z[0].m.map((x) => x.idx)).toEqual([0, 1, 2, 3]);

                // Astral UTF-8 dot match keeps surrogate pairs whole (both default and options: "u").
                const astral = await col.aggregate([
                    { $match: { _id: 2 } },
                    {
                        $project: {
                            _id: 0,
                            d: { $regexFindAll: { input: "a\u{1F600}b", regex: "." } },
                            u: { $regexFindAll: { input: "a\u{1F600}b", regex: ".", options: "u" } },
                        },
                    },
                ]);
                a.expect(astral[0].d.map((x) => [x.match, x.idx])).toEqual([["a", 0], ["\u{1F600}", 1], ["b", 2]]);
                a.expect(astral[0].u.map((x) => [x.match, x.idx])).toEqual([["a", 0], ["\u{1F600}", 1], ["b", 2]]);

                // Unmatched optional capturing group yields null in captures.
                const optCap = await col.aggregate([
                    { $match: { _id: 3 } },
                    {
                        $project: {
                            _id: 0,
                            f: { $regexFind: { input: "abc", regex: "(a)(z)?" } },
                            none: { $regexFind: { input: "abc", regex: "zzz" } },
                            noneAll: { $regexFindAll: { input: "abc", regex: "zzz" } },
                            empty: { $regexFindAll: { input: "", regex: "" } },
                        },
                    },
                ]);
                a.expect(optCap[0].f).toEqual({ match: "a", idx: 0, captures: ["a", null] });
                a.expect(optCap[0].none).toBe(null);
                a.expect(optCap[0].noneAll).toEqual([]);
                a.expect(optCap[0].empty).toEqual([{ match: "", idx: 0, captures: [] }]);

                // >32 capture groups exercises heap capture arrays.
                const manyPat = "(a)".repeat(34);
                const manyIn = "a".repeat(34);
                const many = await col.aggregate([
                    { $match: { _id: 3 } },
                    { $project: { _id: 0, f: { $regexFind: { input: manyIn, regex: manyPat } } } },
                ]);
                a.expect(many[0].f.captures.length).toBe(34);
                a.expect(many[0].f.captures[33]).toBe("a");
            } finally {
                db.close();
            }
        });

        t.it("validates options, $literal RegExp, $facet, DD_MAX_DOC, and >=2048 docs", async (a) => {
            const db = new Database({ name: "regex_err" });
            try {
                const col = db.collection("c");
                const nodes = db.collection("n");
                col.insertMany([
                    { _id: 1, s: "alpha beta 123", emb: [1, 0], nid: "n1" },
                    { _id: 2, s: "alpha gamma 456", emb: [0.9, 0.1], nid: "n2" },
                    { _id: 3, s: 42, emb: [0, 1], nid: "n2" },
                ]);
                nodes.insertMany([
                    { _id: "n1", p: "n2" },
                    { _id: "n2", p: null },
                ]);

                await expectErrAsync(a, () => col.aggregate([{ $project: { x: { $regexMatch: "bad" } } }]), 51103);
                await expectErrAsync(
                    a,
                    () => col.aggregate([{ $project: { x: { $regexMatch: { input: "$s" } } } }]),
                    51103,
                );
                await expectErrAsync(
                    a,
                    () => col.aggregate([
                        { $project: { x: { $regexMatch: { input: "$s", regex: /a/, options: "i" } } } },
                    ]),
                    51107,
                );
                await expectErrAsync(
                    a,
                    () => col.aggregate([{ $project: { x: { $regexMatch: { input: "$s", regex: "[bad" } } } }]),
                    2,
                );
                await expectErrAsync(
                    a,
                    () => col.aggregate([{ $project: { x: { $regexMatch: { input: "$s", regex: "a", bogus: 1 } } } }]),
                    51102,
                );
                await expectErrAsync(
                    a,
                    () => col.aggregate([
                        { $match: { _id: 3 } },
                        { $project: { x: { $regexMatch: { input: "$s", regex: "4" } } } },
                    ]),
                    51104,
                );
                await expectErrAsync(
                    a,
                    () => col.aggregate([
                        { $project: { x: { $regexMatch: { input: "$s", regex: { $literal: /a/ }, options: "i" } } } },
                    ]),
                    51107,
                );
                await expectErrAsync(
                    a,
                    () => col.aggregate([
                        { $project: { x: { $regexMatch: { input: "$s", regex: "a", options: 123 } } } },
                    ]),
                    51106,
                );
                await expectErrAsync(
                    a,
                    () => col.aggregate([
                        { $project: { x: { $regexMatch: { input: "$s", regex: 123 } } } },
                    ]),
                    51105,
                );
                await expectErrAsync(
                    a,
                    () => col.aggregate([
                        { $project: { x: { $regexMatch: { input: "$s", regex: "a", options: "q" } } } },
                    ]),
                    2,
                );
                // Invalid literal regex inside $facet must reject at compile time (even on 0 docs).
                await expectErrAsync(
                    a,
                    () => db.collection("empty").aggregate([
                        { $facet: { b: [{ $project: { x: { $regexFind: { input: "$s", regex: "[bad" } } } }] } },
                    ]),
                    2,
                );
                // DD_MAX_DOC guard on oversized $regexFindAll output.
                await expectErrAsync(
                    a,
                    () => col.aggregate([
                        { $match: { _id: 1 } },
                        { $project: { x: { $regexFindAll: { input: "x".repeat(600000), regex: "" } } } },
                    ]),
                    10334,
                );
                // Dynamic options & >=2048 docs stay safely on JS thread.
                const big = db.collection("big");
                const rows = [];
                for (let i = 0; i < 2100; i++) {
                    rows.push({ _id: i, s: i % 2 === 0 ? "Hello World" : "bye", o: "i" });
                }
                big.insertMany(rows);
                const br = await big.aggregate([
                    { $project: { m: { $regexMatch: { input: "$s", regex: "hello", options: "$o" } } } },
                    { $match: { m: true } },
                    { $count: "n" },
                ]);
                a.expect(br[0].n).toBe(1050);

                // Composes cleanly with $search + $graphLookup + $regexFind.
                const combo = await col.aggregate([
                    { $search: { query: "alpha", path: "s", limit: 5 } },
                    {
                        $graphLookup: {
                            from: "n",
                            startWith: "$nid",
                            connectFromField: "p",
                            connectToField: "_id",
                            as: "anc",
                        },
                    },
                    { $addFields: { num: { $regexFind: { input: "$s", regex: "(\\d+)" } } } },
                    { $sort: { _id: 1 } },
                ]);
                a.expect(combo.length).toBe(2);
                a.expect(combo[0].num.captures[0]).toBe("123");
                a.expect(combo[1].num.captures[0]).toBe("456");
                a.expect(combo[0].anc.length).toBe(2);
            } finally {
                db.close();
            }
        });
    });
});

m.run();

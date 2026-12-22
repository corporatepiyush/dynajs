// covers: contract dyna:docdb.Collection.explain -- partial index planning, regex capture/budget, $trim chars, graphLookup
import { Database, DocDBError } from "dyna:docdb";
import { Decimal128 } from "dyna:serialize";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:docdb-deep-fixes");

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
    c.fn("regex_surrogate_captures", (t) => {
        t.it("keeps surrogate pairs whole in capture groups and avoids duplicating trailing half", async (a) => {
            const db = new Database({ name: "re_cap_snap" });
            try {
                const col = db.collection("s");
                col.insertOne({ _id: 1, t: "\u{1F600}", t2: "a\u{1F600}b" });
                const r = await col.aggregate([
                    {
                        $project: {
                            _id: 0,
                            one: { $regexFind: { input: "$t", regex: "(.)" } },
                            two: { $regexFind: { input: "$t", regex: "(.)(.)" } },
                            all: { $regexFindAll: { input: "$t2", regex: "(.)" } },
                            allU: { $regexFindAll: { input: "$t2", regex: "(.)", options: "u" } },
                        },
                    },
                ]);
                a.expect(r[0].one).toEqual({ match: "\u{1F600}", idx: 0, captures: ["\u{1F600}"] });
                a.expect(r[0].two).toEqual({ match: "\u{1F600}", idx: 0, captures: ["\u{1F600}", ""] });
                a.expect(r[0].all.map((x) => [x.match, x.idx, x.captures])).toEqual([
                    ["a", 0, ["a"]],
                    ["\u{1F600}", 1, ["\u{1F600}"]],
                    ["b", 2, ["b"]],
                ]);
                a.expect(r[0].allU.map((x) => [x.match, x.idx, x.captures])).toEqual([
                    ["a", 0, ["a"]],
                    ["\u{1F600}", 1, ["\u{1F600}"]],
                    ["b", 2, ["b"]],
                ]);

                // Lone trailing surrogate match collapses and is skipped rather than emitting phantom "".
                const lone = await col.aggregate([
                    {
                        $project: {
                            _id: 0,
                            f: { $regexFind: { input: "$t", regex: "[\\uDC00-\\uDFFF]" } },
                            fa: { $regexFindAll: { input: "$t", regex: "[\\uDC00-\\uDFFF]" } },
                        },
                    },
                ]);
                a.expect(lone[0].f).toBe(null);
                a.expect(lone[0].fa).toEqual([]);
            } finally {
                db.close();
            }
        });
    });

    c.fn("partial_index_planner", (t) => {
        t.it("uses partial indexes iff the query provably implies partialFilterExpression", async (a) => {
            const db = new Database({ name: "partial_plan" });
            try {
                const col = db.collection("d");
                col.createIndex({ active: 1, val: 1 }, { partialFilterExpression: { active: true } });
                col.createIndex(
                    { score: 1 },
                    { name: "score_pos", partialFilterExpression: { status: "ok", score: { $gt: 0 } } },
                );
                const rows = [];
                for (let i = 0; i < 200; i++) {
                    rows.push({
                        _id: i,
                        active: i % 2 === 0,
                        val: i,
                        status: i % 3 === 0 ? "ok" : "bad",
                        score: i - 50,
                    });
                }
                rows.push({ _id: 999, active: false, val: 10, status: "ok", score: NaN });
                col.insertMany(rows);

                const stage = (flt, opts) => {
                    const wp = col.explain(flt, opts).queryPlanner.winningPlan;
                    return wp.stage === "FETCH" && wp.inputStage ? wp.inputStage.stage : wp.stage;
                };
                a.expect(stage({ active: true })).toBe("IXSCAN");
                a.expect(stage({ active: true, val: { $gte: 10, $lte: 50 } })).toBe("IXSCAN");
                a.expect(stage({ active: false })).toBe("COLLSCAN");
                a.expect(stage({ val: 10 })).toBe("COLLSCAN");
                a.expect(stage({ $or: [{ active: true, val: 2 }, { val: 4 }] })).toBe("COLLSCAN");
                a.expect(stage({ $or: [{ active: true, val: 2 }, { active: true, val: 4 }] })).toBe("OR");
                a.expect(stage({ status: "ok" })).toBe("COLLSCAN");
                a.expect(stage({ status: "ok", score: { $gt: -1 } })).toBe("COLLSCAN");
                a.expect(stage({ status: "ok", score: { $gte: 10 } })).toBe("IXSCAN");
                a.expect(stage({ status: "ok", score: NaN })).toBe("COLLSCAN");
                a.expect(stage({ status: "ok", score: { $in: [1, 2, 3] } })).toBe("IXSCAN");
                a.expect(stage({ status: "ok", score: { $in: [1, -2] } })).toBe("COLLSCAN");

                // Exact counts match full scan results.
                a.expect(col.countDocuments({ active: true })).toBe(100);
                const cnt = await col.aggregate([{ $match: { active: true } }, { $count: "n" }]);
                a.expect(cnt[0].n).toBe(100);
                a.expect(col.countDocuments({ active: false })).toBe(101);
                a.expect(col.countDocuments({ active: true, val: { $gte: 100 } })).toBe(50);

                // Sort plan using partial index produces exact order.
                const sorted = col.find({ active: true }, { sort: { active: 1, val: -1 }, limit: 3 });
                a.expect(sorted.map((d) => d._id)).toEqual([198, 196, 194]);

                // $exists: true partial index must NOT match { x: null } queries.
                const stageOf = (cc, flt) => {
                    const wp = cc.explain(flt).queryPlanner.winningPlan;
                    return wp.stage === "FETCH" && wp.inputStage ? wp.inputStage.stage : wp.stage;
                };
                const col2 = db.collection("ex");
                col2.createIndex({ x: 1 }, { partialFilterExpression: { x: { $exists: true } } });
                col2.insertMany([{ _id: 1, x: 5 }, { _id: 2, x: null }, { _id: 3 }]);
                a.expect(stageOf(col2, { x: null })).toBe("COLLSCAN");
                a.expect(col2.find({ x: null }).map((d) => d._id).sort()).toEqual([2, 3]);
                a.expect(stageOf(col2, { x: { $gt: 0 } })).toBe("IXSCAN");
                a.expect(col2.countDocuments({ x: { $gt: 0 } })).toBe(1);

                // DD_OP_TYPE cross-type equality must NOT use partial index (int vs double; null vs missing).
                const col3 = db.collection("tp");
                col3.createIndex({ a: 1 }, { partialFilterExpression: { a: { $type: "int" } } });
                col3.insertMany([{ _id: 1, a: 5 }, { _id: 2, a: 5.0 }, { _id: 3, a: new Decimal128("5") }]);
                a.expect(stageOf(col3, { a: 5 })).toBe("COLLSCAN");
                a.expect(col3.find({ a: 5 }).map((d) => d._id).sort()).toEqual([1, 2, 3]);

                const col4 = db.collection("tpn");
                col4.createIndex({ a: 1 }, { partialFilterExpression: { a: { $type: "null" } } });
                col4.insertMany([{ _id: 1, a: null }, { _id: 2 }]);
                a.expect(stageOf(col4, { a: null })).toBe("COLLSCAN");
                a.expect(col4.find({ a: null }).map((d) => d._id).sort()).toEqual([1, 2]);

                // Decimal128("NaN") must NOT match numeric range partial indexes.
                const col5 = db.collection("dnan");
                col5.createIndex({ a: 1 }, { partialFilterExpression: { a: { $lte: 5 } } });
                const dnan = new Decimal128("NaN");
                col5.insertMany([{ _id: 1, a: 3 }, { _id: 2, a: dnan }]);
                a.expect(stageOf(col5, { a: dnan })).toBe("COLLSCAN");
                a.expect(col5.find({ a: dnan }).map((d) => d._id)).toEqual([2]);
                a.expect(stageOf(col5, { a: { $lte: dnan } })).toBe("COLLSCAN");
                a.expect(col5.find({ a: { $lte: dnan } }).map((d) => d._id)).toEqual([2]);
            } finally {
                db.close();
            }
        });
    });

    c.fn("trim_object_and_chars", (t) => {
        t.it("supports object { input, chars? } with ASCII and UTF-8 plus unary form", async (a) => {
            const db = new Database({ name: "trim_obj" });
            try {
                const col = db.collection("t");
                col.insertOne({
                    _id: 1,
                    s: "  hello \t ",
                    u: "\u{1F600}\u00e9hi!\u00e9\u{1F600}",
                    p: "xyxabcyxy",
                    num: 42,
                    nu: null,
                });
                const r = await col.aggregate([
                    {
                        $project: {
                            _id: 0,
                            tUnary: { $trim: "$s" },
                            tObj: { $trim: { input: "$s" } },
                            tAscii: { $trim: { input: "$p", chars: "xy" } },
                            lAscii: { $ltrim: { input: "$p", chars: "xy" } },
                            rAscii: { $rtrim: { input: "$p", chars: "xy" } },
                            tUtf8: { $trim: { input: "$u", chars: "\u{1F600}\u00e9" } },
                            lUtf8: { $ltrim: { input: "$u", chars: "\u{1F600}\u00e9" } },
                            rUtf8: { $rtrim: { input: "$u", chars: "\u{1F600}\u00e9" } },
                            emptyChars: { $trim: { input: "$s", chars: "" } },
                            emptyIn: { $trim: { input: "", chars: "x" } },
                            nullIn: { $trim: { input: "$nu", chars: "x" } },
                            nullChars: { $trim: { input: "$s", chars: "$nu" } },
                            nested: { $ltrim: { $rtrim: "$s" } },
                        },
                    },
                ]);
                a.expect(r[0]).toEqual({
                    tUnary: "hello",
                    tObj: "hello",
                    tAscii: "abc",
                    lAscii: "abcyxy",
                    rAscii: "xyxabc",
                    tUtf8: "hi!",
                    lUtf8: "hi!\u00e9\u{1F600}",
                    rUtf8: "\u{1F600}\u00e9hi!",
                    emptyChars: "  hello \t ",
                    emptyIn: "",
                    nullIn: null,
                    nullChars: null,
                    nested: "hello",
                });

                await expectErrAsync(a, () => col.aggregate([{ $project: { x: { $trim: {} } } }]), 50696);
                await expectErrAsync(a, () => col.aggregate([{ $project: { x: { $ltrim: { chars: "x" } } } }]), 50696);
                await expectErrAsync(
                    a,
                    () => col.aggregate([{ $project: { x: { $rtrim: { input: "$s", bad: 1 } } } }]),
                    50698,
                );
                await expectErrAsync(
                    a,
                    () => col.aggregate([{ $project: { x: { $trim: { input: "$num" } } } }]),
                    50699,
                );
                await expectErrAsync(
                    a,
                    () => col.aggregate([{ $project: { x: { $trim: { input: "$s", chars: 123 } } } }]),
                    50700,
                );
                await expectErrAsync(
                    a,
                    () => col.aggregate([{ $project: { x: { $trim: { $bad: 1, input: "$s" } } } }]),
                    50698,
                );
                await expectErrAsync(
                    a,
                    () => col.aggregate([{ $project: { x: { $trim: { input: {} } } } }]),
                    50699,
                );

                // Computed input >256B into $trim (catches c->buf realloc UAF) + >32B non-ASCII sorted chars.
                const bigChars = "\u00e9\u00e8\u00ea\u00eb\u00e0\u00e1\u00e2\u00e3\u00e4\u00f1\u00fc\u00f6\u00e7"
                    + "\u{1F600}\u{1F601}\u{1F602}\u{1F603}";
                const big = await col.aggregate([
                    {
                        $project: {
                            _id: 0,
                            c: { $trim: { input: { $concat: ["a".repeat(300), "  "] }, chars: " " } },
                            u: {
                                $trim: {
                                    input: { $concat: ["\u{1F600}", "Z".repeat(260), "\u00e9"] },
                                    chars: bigChars,
                                },
                            },
                        },
                    },
                ]);
                a.expect(big[0].c.length).toBe(300);
                a.expect(big[0].u.length).toBe(260);
            } finally {
                db.close();
            }
        });
    });

    c.fn("graphLookup_array_edges_dedup", (t) => {
        t.it("traverses dotted arrays without losing or duplicating reachable nodes", async (a) => {
            const db = new Database({ name: "gl_arr" });
            try {
                const g = db.collection("g");
                g.insertMany([
                    { _id: "a", edges: [{ to: ["b", "c"] }, { to: "b" }] },
                    { _id: "b", edges: [{ to: ["c", "d"] }] },
                    { _id: "c", edges: [{ to: [] }] },
                    { _id: "d", edges: [] },
                ]);
                const r = await g.aggregate([
                    { $match: { _id: "a" } },
                    {
                        $graphLookup: {
                            from: "g",
                            startWith: "$_id",
                            connectFromField: "edges.to",
                            connectToField: "_id",
                            as: "reach",
                            depthField: "dep",
                        },
                    },
                ]);
                const ids = r[0].reach.map((x) => x._id).sort();
                a.expect(ids).toEqual(["a", "b", "c", "d"]);
                const dm = Object.fromEntries(r[0].reach.map((x) => [x._id, x.dep]));
                a.expect(dm).toEqual({ a: 0, b: 1, c: 1, d: 2 });
            } finally {
                db.close();
            }
        });
    });
});

m.run();

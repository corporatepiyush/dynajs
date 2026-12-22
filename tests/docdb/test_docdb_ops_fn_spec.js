// covers: contract dyna:docdb.Collection.aggregate -- 27 new MongoDB math, bitwise, array, set, string, object, and stdDev operators
import { Database, DocDBError } from "dyna:docdb";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:docdb-ops");

async function withCol(docs, fn) {
    const db = new Database({ name: "ops_test" });
    try {
        const col = db.collection("items");
        if (docs.length > 0) col.insertMany(docs);
        return await fn(col);
    } finally {
        db.close();
    }
}

async function proj(col, expr, id = 1) {
    const rows = await col.aggregate([
        { $match: { _id: id } },
        { $project: { _id: 0, v: expr } },
    ]);
    return rows.length ? rows[0].v : undefined;
}

async function expectErr(a, col, expr, code) {
    let threw = false;
    try {
        await col.aggregate([{ $project: { _id: 0, v: expr } }]);
    } catch (e) {
        threw = true;
        a.expect(e instanceof DocDBError).toBe(true);
        if (code !== undefined) a.expect(e.code).toBe(code);
    }
    a.expect(threw).toBe(true);
}

m.cls("Collection", (c) => {
    c.fn("aggregate_math", (t) => {
        t.it("evaluates $ln, $log10, $log, $exp with NaN, Inf, nullish, and domain errors", async (a) => {
            await withCol([
                { _id: 1, x: Math.E, y: 1000, n: 8, b: 2, z: 0, neg: -1, s: "hi", nu: null, nan: NaN, inf: Infinity },
            ], async (col) => {
                a.expect(Math.abs((await proj(col, { $ln: "$x" })) - 1) < 1e-12).toBe(true);
                a.expect(Math.abs((await proj(col, { $log10: "$y" })) - 3) < 1e-12).toBe(true);
                a.expect(Math.abs((await proj(col, { $log: ["$n", "$b"] })) - 3) < 1e-12).toBe(true);
                a.expect(Math.abs((await proj(col, { $exp: 1 })) - Math.E) < 1e-12).toBe(true);
                a.expect(await proj(col, { $exp: 0 })).toBe(1);
                a.expect(await proj(col, { $exp: 1000 })).toBe(Infinity);
                a.expect(await proj(col, { $ln: "$inf" })).toBe(Infinity);
                a.expect(await proj(col, { $log10: "$inf" })).toBe(Infinity);
                a.expect(Number.isNaN(await proj(col, { $ln: "$nan" }))).toBe(true);
                a.expect(Number.isNaN(await proj(col, { $log10: "$nan" }))).toBe(true);
                a.expect(Number.isNaN(await proj(col, { $log: ["$nan", 2] }))).toBe(true);
                a.expect(Number.isNaN(await proj(col, { $log: [8, "$nan"] }))).toBe(true);

                a.expect(await proj(col, { $ln: "$nu" })).toBe(null);
                a.expect(await proj(col, { $ln: "$missing" })).toBe(null);
                a.expect(await proj(col, { $log10: "$nu" })).toBe(null);
                a.expect(await proj(col, { $log: ["$nu", 2] })).toBe(null);
                a.expect(await proj(col, { $log: [8, "$missing"] })).toBe(null);
                a.expect(await proj(col, { $exp: "$nu" })).toBe(null);

                await expectErr(a, col, { $ln: "$z" }, 28766);
                await expectErr(a, col, { $ln: "$neg" }, 28766);
                await expectErr(a, col, { $ln: -0.0 }, 28766);
                await expectErr(a, col, { $log10: "$z" }, 28761);
                await expectErr(a, col, { $log10: "$neg" }, 28761);
                await expectErr(a, col, { $log: [8, 1] }, 28758);
                await expectErr(a, col, { $log: [0, 2] }, 28758);
                await expectErr(a, col, { $log: [8, -2] }, 28758);
                await expectErr(a, col, { $ln: "$s" }, 28765);
                await expectErr(a, col, { $log: ["$s", 2] }, 28765);
                await expectErr(a, col, { $exp: "$s" }, 28765);
            });
        });

        t.it("evaluates $trunc with exact int64 negative places, overflow, NaN/Inf, and -0 normalization", async (a) => {
            await withCol([
                {
                    _id: 1,
                    d: 1234.5678,
                    neg: -1234.5678,
                    i: 123,
                    big: 9007199254740993n,
                    huge: 1e300,
                    tiny: -0.001,
                    nan: NaN,
                    inf: Infinity,
                    s: "x",
                    nu: null,
                },
            ], async (col) => {
                a.expect(await proj(col, { $trunc: "$d" })).toBe(1234);
                a.expect(await proj(col, { $trunc: ["$d", 2] })).toBe(1234.56);
                a.expect(await proj(col, { $trunc: ["$neg", 2] })).toBe(-1234.56);
                a.expect(await proj(col, { $trunc: ["$d", 0] })).toBe(1234);
                a.expect(await proj(col, { $trunc: ["$d", -2] })).toBe(1200);
                a.expect(await proj(col, { $trunc: ["$neg", -2] })).toBe(-1200);
                a.expect(await proj(col, { $trunc: ["$i", -1] })).toBe(120);
                a.expect(await proj(col, { $trunc: ["$i", -19] })).toBe(0);
                a.expect(await proj(col, { $trunc: ["$i", 3] })).toBe(123);
                a.expect(await proj(col, { $trunc: ["$big", -1] })).toBe(9007199254740990);
                a.expect(await proj(col, { $trunc: ["$big", 2] })).toBe(9007199254740993n);
                a.expect(await proj(col, { $trunc: ["$huge", 100] })).toBe(1e300);
                a.expect(Object.is(await proj(col, { $trunc: "$tiny" }), 0)).toBe(true);
                a.expect(Object.is(await proj(col, { $trunc: -0.0 }), 0)).toBe(true);
                a.expect(Number.isNaN(await proj(col, { $trunc: "$nan" }))).toBe(true);
                a.expect(await proj(col, { $trunc: "$inf" })).toBe(Infinity);
                a.expect(await proj(col, { $trunc: "$nu" })).toBe(null);
                a.expect(await proj(col, { $trunc: ["$d", "$missing"] })).toBe(null);
                a.expect(await proj(col, { $trunc: ["$d", -20] })).toBe(0);

                await expectErr(a, col, { $trunc: "$s" }, 28765);
                await expectErr(a, col, { $trunc: ["$d", 1.5] }, 51081);
                await expectErr(a, col, { $trunc: ["$d", "2"] }, 51081);
                await expectErr(a, col, { $trunc: ["$d", -21] }, 51082);
                await expectErr(a, col, { $trunc: ["$d", 101] }, 51082);
                await expectErr(a, col, { $trunc: ["$d", 1e20] }, 51082);
            });
        });
    });

    c.fn("aggregate_bitwise", (t) => {
        t.it("evaluates $bitAnd, $bitOr, $bitXor, $bitNot for int32, int64/bigint, sign-ext, nullish, and errors", async (a) => {
            await withCol([
                { _id: 1, a: 0b1100, b: 0b1010, neg: -1, big: 0x100000005n, huge: 0x20000000000005n, mask: 0x0f, f: 1.5, nu: null },
            ], async (col) => {
                a.expect(await proj(col, { $bitAnd: ["$a", "$b"] })).toBe(0b1000);
                a.expect(await proj(col, { $bitOr: ["$a", "$b"] })).toBe(0b1110);
                a.expect(await proj(col, { $bitXor: ["$a", "$b"] })).toBe(0b0110);
                a.expect(await proj(col, { $bitAnd: ["$a"] })).toBe(0b1100);
                a.expect(await proj(col, { $bitOr: ["$a"] })).toBe(0b1100);
                a.expect(await proj(col, { $bitXor: ["$a"] })).toBe(0b1100);
                a.expect(await proj(col, { $bitNot: 0 })).toBe(-1);
                a.expect(await proj(col, { $bitNot: 5 })).toBe(-6);
                a.expect(await proj(col, { $bitNot: -2147483648 })).toBe(2147483647);
                a.expect(await proj(col, { $bitAnd: [] })).toBe(-1);
                a.expect(await proj(col, { $bitOr: [] })).toBe(0);
                a.expect(await proj(col, { $bitXor: [] })).toBe(0);

                a.expect(await proj(col, { $bitAnd: ["$big", "$mask"] })).toBe(5);
                a.expect(await proj(col, { $bitAnd: ["$neg", "$big"] })).toBe(0x100000005);
                a.expect(await proj(col, { $bitOr: ["$big", 2] })).toBe(0x100000007);
                a.expect(await proj(col, { $bitXor: ["$big", 1] })).toBe(0x100000004);
                a.expect(await proj(col, { $bitNot: "$big" })).toBe(-0x100000006);
                a.expect(await proj(col, { $bitOr: ["$huge", 2] })).toBe(0x20000000000007n);
                a.expect(await proj(col, { $bitXor: ["$huge", 1] })).toBe(0x20000000000004n);
                a.expect(await proj(col, { $bitNot: "$huge" })).toBe(~0x20000000000005n);

                a.expect(await proj(col, { $bitAnd: ["$a", "$nu"] })).toBe(null);
                a.expect(await proj(col, { $bitAnd: ["$big", "$nu"] })).toBe(null);
                a.expect(await proj(col, { $bitOr: ["$missing", "$a"] })).toBe(null);
                a.expect(await proj(col, { $bitNot: "$nu" })).toBe(null);

                await expectErr(a, col, { $bitAnd: ["$a", "$f"] }, 28765);
                await expectErr(a, col, { $bitNot: "$f" }, 28765);
            });
        });
    });

    c.fn("aggregate_array", (t) => {
        t.it("evaluates $reverseArray, $indexOfArray, $range, $allElementsTrue, $anyElementTrue", async (a) => {
            await withCol([
                {
                    _id: 1,
                    arr: [10, 20, 30, 20, 40],
                    eqArr: [1, 1.0, NaN, null],
                    empty: [],
                    allT: [1, "a", true, [], {}, NaN],
                    hasF: [1, 0, true],
                    allF: [false, 0, -0.0, null],
                    nanArr: [NaN],
                    nu: null,
                    s: "nope",
                },
            ], async (col) => {
                a.expect(await proj(col, { $reverseArray: "$arr" })).toEqual([40, 20, 30, 20, 10]);
                a.expect(await proj(col, { $reverseArray: "$empty" })).toEqual([]);
                a.expect(await proj(col, { $reverseArray: [] })).toEqual([]);
                a.expect(await proj(col, { $reverseArray: "$nu" })).toBe(null);
                a.expect(await proj(col, { $reverseArray: "$missing" })).toBe(null);
                await expectErr(a, col, { $reverseArray: "$s" }, 34435);

                a.expect(await proj(col, { $indexOfArray: ["$arr", 20] })).toBe(1);
                a.expect(await proj(col, { $indexOfArray: ["$arr", 20, 2] })).toBe(3);
                a.expect(await proj(col, { $indexOfArray: ["$arr", 20, 2, 3] })).toBe(-1);
                a.expect(await proj(col, { $indexOfArray: ["$arr", 20, 4, 1] })).toBe(-1);
                a.expect(await proj(col, { $indexOfArray: ["$arr", 99] })).toBe(-1);
                a.expect(await proj(col, { $indexOfArray: ["$arr", 20, 10] })).toBe(-1);
                a.expect(await proj(col, { $indexOfArray: ["$arr", 20, 0, 999] })).toBe(1);
                a.expect(await proj(col, { $indexOfArray: ["$arr", "$missing"] })).toBe(-1);
                a.expect(await proj(col, { $indexOfArray: ["$eqArr", 1.0] })).toBe(0);
                a.expect(await proj(col, { $indexOfArray: ["$eqArr", null] })).toBe(3);
                a.expect(await proj(col, { $indexOfArray: ["$nu", 20] })).toBe(null);
                await expectErr(a, col, { $indexOfArray: ["$s", 20] }, 40090);
                await expectErr(a, col, { $indexOfArray: ["$arr", 20, -1] }, 40097);
                await expectErr(a, col, { $indexOfArray: ["$arr", 20, 1.5] }, 40096);
                await expectErr(a, col, { $indexOfArray: ["$arr", 20, 0, -2] }, 40097);
                await expectErr(a, col, { $indexOfArray: ["$arr", 20, 0, 2.5] }, 40096);

                a.expect(await proj(col, { $range: [0, 5] })).toEqual([0, 1, 2, 3, 4]);
                a.expect(await proj(col, { $range: [0, 10, 3] })).toEqual([0, 3, 6, 9]);
                a.expect(await proj(col, { $range: [5, 0, -2] })).toEqual([5, 3, 1]);
                a.expect(await proj(col, { $range: [5, 0] })).toEqual([]);
                a.expect(await proj(col, { $range: [9223372036854775806n, 9223372036854775807n, 5n] })).toEqual([9223372036854775806n]);
                a.expect((await proj(col, { $range: [0, 100000] })).length).toBe(100000);
                await expectErr(a, col, { $range: [0, 5, 0] }, 34443);
                await expectErr(a, col, { $range: [0, 5, 1.5] }, 34440);
                await expectErr(a, col, { $range: [null, 5] }, 34440);
                await expectErr(a, col, { $range: [0, 100001] }, undefined);

                a.expect(await proj(col, { $allElementsTrue: "$allT" })).toBe(true);
                a.expect(await proj(col, { $allElementsTrue: "$empty" })).toBe(true);
                a.expect(await proj(col, { $allElementsTrue: "$hasF" })).toBe(false);
                a.expect(await proj(col, { $anyElementTrue: "$hasF" })).toBe(true);
                a.expect(await proj(col, { $anyElementTrue: "$allF" })).toBe(false);
                a.expect(await proj(col, { $anyElementTrue: "$nanArr" })).toBe(true);
                a.expect(await proj(col, { $anyElementTrue: "$empty" })).toBe(false);
                a.expect(await proj(col, { $allElementsTrue: [] })).toBe(true);
                a.expect(await proj(col, { $anyElementTrue: [] })).toBe(false);
                await expectErr(a, col, { $allElementsTrue: "$s" }, 17040);
                await expectErr(a, col, { $allElementsTrue: "$nu" }, 17040);
                await expectErr(a, col, { $anyElementTrue: "$s" }, 17040);
                await expectErr(a, col, { $anyElementTrue: "$missing" }, 17040);
            });
        });
    });

    c.fn("aggregate_set", (t) => {
        t.it("evaluates $setUnion, $setIntersection, $setDifference, $setEquals, $setIsSubset", async (a) => {
            await withCol([
                {
                    _id: 1,
                    a: [1, 2, 2, 3],
                    b: [2, 3, 4, 4],
                    c: [3, 5],
                    d: [9],
                    sameA: [3, 1.0, 2, 1],
                    sub: [2, 3],
                    nested1: [{ x: 1 }, [2, 3], 0],
                    nested2: [[2, 3], { x: 1 }, -0.0],
                    empty: [],
                    nu: null,
                    s: "bad",
                },
            ], async (col) => {
                a.expect(await proj(col, { $setUnion: ["$a", "$b"] })).toEqual([1, 2, 3, 4]);
                a.expect(await proj(col, { $setUnion: [] })).toEqual([]);
                a.expect(await proj(col, { $setUnion: ["$a", "$nu"] })).toBe(null);

                a.expect(await proj(col, { $setIntersection: ["$a", "$b"] })).toEqual([2, 3]);
                a.expect(await proj(col, { $setIntersection: ["$a", "$b", "$c"] })).toEqual([3]);
                a.expect(await proj(col, { $setIntersection: ["$a", "$d", "$b", "$c"] })).toEqual([]);
                a.expect(await proj(col, { $setIntersection: ["$a"] })).toEqual([1, 2, 3]);
                a.expect(await proj(col, { $setIntersection: [] })).toEqual([]);
                a.expect(await proj(col, { $setIntersection: ["$a", "$missing"] })).toBe(null);

                a.expect(await proj(col, { $setDifference: ["$a", "$b"] })).toEqual([1]);
                a.expect(await proj(col, { $setDifference: ["$b", "$a"] })).toEqual([4]);
                a.expect(await proj(col, { $setDifference: ["$a", "$nu"] })).toBe(null);

                a.expect(await proj(col, { $setEquals: ["$a", "$sameA"] })).toBe(true);
                a.expect(await proj(col, { $setEquals: ["$nested1", "$nested2"] })).toBe(true);
                a.expect(await proj(col, { $setEquals: ["$a", "$b"] })).toBe(false);
                a.expect(await proj(col, { $setEquals: ["$a"] })).toBe(true);
                await expectErr(a, col, { $setEquals: ["$a", "$nu"] }, 17043);
                await expectErr(a, col, { $setEquals: [] }, 16020);

                a.expect(await proj(col, { $setIsSubset: ["$sub", "$a"] })).toBe(true);
                a.expect(await proj(col, { $setIsSubset: ["$empty", "$a"] })).toBe(true);
                a.expect(await proj(col, { $setIsSubset: ["$b", "$a"] })).toBe(false);
                await expectErr(a, col, { $setIsSubset: ["$sub", "$nu"] }, 17043);
                await expectErr(a, col, { $setIsSubset: ["$s", "$a"] }, 17043);

                await expectErr(a, col, { $setUnion: ["$a", "$s"] }, 17043);
                await expectErr(a, col, { $setDifference: ["$s", "$a"] }, 17043);
            });
        });
    });

    c.fn("aggregate_string_and_object", (t) => {
        t.it("evaluates $ltrim, $rtrim, $strcasecmp, $replaceOne, $replaceAll, $arrayToObject", async (a) => {
            const kmpIn = "a".repeat(20000) + "b";
            const kmpFind = "a".repeat(200) + "c";
            await withCol([
                {
                    _id: 1,
                    ws: " \t\n\fhello\r\v ",
                    allWs: " \t\r\n",
                    sa: "AbC",
                    sb: "abc",
                    sc: "abd",
                    txt: "foo bar foo baz foo",
                    kmpIn,
                    kmpFind,
                    pairsObj: [{ k: "a", v: 1 }, { k: "b", v: 2 }],
                    pairsArr: [["x", 10], ["y", 20]],
                    dupObj: [{ k: "a", v: 1 }, { k: "b", v: 2 }, { k: "a", v: 9 }],
                    extraFld: [{ k: "a", v: 1, extra: 2 }],
                    missingV: [{ k: "a" }],
                    badLen: [["onlyone"]],
                    badLen3: [["a", 1, 2]],
                    badKey: [{ k: 123, v: 1 }],
                    nulKey: [{ k: "a\0b", v: 1 }],
                    nu: null,
                    num: 42,
                },
            ], async (col) => {
                a.expect(await proj(col, { $ltrim: "$ws" })).toBe("hello\r\v ");
                a.expect(await proj(col, { $rtrim: "$ws" })).toBe(" \t\n\fhello");
                a.expect(await proj(col, { $ltrim: "$allWs" })).toBe("");
                a.expect(await proj(col, { $rtrim: "" })).toBe("");
                a.expect(await proj(col, { $ltrim: "$nu" })).toBe(null);
                a.expect(await proj(col, { $rtrim: "$missing" })).toBe(null);
                await expectErr(a, col, { $ltrim: "$num" }, 50699);
                await expectErr(a, col, { $rtrim: "$num" }, 50699);

                a.expect(await proj(col, { $strcasecmp: ["$sa", "$sb"] })).toBe(0);
                a.expect(await proj(col, { $strcasecmp: ["$sa", "$sc"] })).toBe(-1);
                a.expect(await proj(col, { $strcasecmp: ["$sc", "$sa"] })).toBe(1);
                a.expect(await proj(col, { $strcasecmp: ["ab", "abc"] })).toBe(-1);
                a.expect(await proj(col, { $strcasecmp: ["$nu", ""] })).toBe(0);
                a.expect(await proj(col, { $strcasecmp: ["$nu", "a"] })).toBe(-1);
                await expectErr(a, col, { $strcasecmp: ["$num", "x"] }, 16007);

                a.expect(await proj(col, { $replaceOne: { input: "$txt", find: "foo", replacement: "qux" } })).toBe("qux bar foo baz foo");
                a.expect(await proj(col, { $replaceAll: { input: "$txt", find: "foo", replacement: "qux" } })).toBe("qux bar qux baz qux");
                a.expect(await proj(col, { $replaceAll: { input: "aaa", find: "aa", replacement: "b" } })).toBe("ba");
                a.expect(await proj(col, { $replaceAll: { input: "a", find: "a", replacement: "aa" } })).toBe("aa");
                a.expect(await proj(col, { $replaceAll: { input: "ababa", find: "aba", replacement: "" } })).toBe("ba");
                a.expect(await proj(col, { $replaceAll: { input: "abc", find: "", replacement: "X" } })).toBe("abc");
                a.expect(await proj(col, { $replaceAll: { input: "", find: "a", replacement: "X" } })).toBe("");
                a.expect(await proj(col, { $replaceOne: { input: "abc", find: "z", replacement: "X" } })).toBe("abc");
                a.expect(await proj(col, { $replaceAll: { input: "$kmpIn", find: "$kmpFind", replacement: "Z" } })).toBe(kmpIn);
                a.expect(await proj(col, { $replaceAll: { input: "$nu", find: "a", replacement: "b" } })).toBe(null);
                a.expect(await proj(col, { $replaceAll: { input: "abc", find: "$nu", replacement: "b" } })).toBe(null);
                await expectErr(a, col, { $replaceOne: { input: "$num", find: "a", replacement: "b" } }, 51745);

                a.expect(await proj(col, { $arrayToObject: "$pairsObj" })).toEqual({ a: 1, b: 2 });
                a.expect(await proj(col, { $arrayToObject: "$pairsArr" })).toEqual({ x: 10, y: 20 });
                a.expect(await proj(col, { $arrayToObject: [] })).toEqual({});
                a.expect(await proj(col, { $arrayToObject: "$nu" })).toBe(null);
                const dedup = await col.aggregate([
                    { $match: { _id: 1 } },
                    { $project: { _id: 0, o: { $arrayToObject: "$dupObj" } } },
                    { $project: { o: 1, aVal: "$o.a" } },
                ]);
                a.expect(dedup[0].o).toEqual({ b: 2, a: 9 });
                a.expect(dedup[0].aVal).toBe(9);
                await expectErr(a, col, { $arrayToObject: "$num" }, 40391);
                await expectErr(a, col, { $arrayToObject: "$extraFld" }, 40392);
                await expectErr(a, col, { $arrayToObject: "$missingV" }, 40392);
                await expectErr(a, col, { $arrayToObject: "$badLen" }, 40392);
                await expectErr(a, col, { $arrayToObject: "$badLen3" }, 40392);
                await expectErr(a, col, { $arrayToObject: "$badKey" }, 40393);
                await expectErr(a, col, { $arrayToObject: "$nulKey" }, 40393);
            });
        });
    });

    c.fn("aggregate_stddev", (t) => {
        t.it("computes $stdDevPop and $stdDevSamp accurately with Welford stability and extremes", async (a) => {
            await withCol([
                { _id: 1, g: "base", v: 2 },
                { _id: 2, g: "base", v: 4 },
                { _id: 3, g: "base", v: 4 },
                { _id: 4, g: "base", v: 4 },
                { _id: 5, g: "base", v: 5 },
                { _id: 6, g: "base", v: 5 },
                { _id: 7, g: "base", v: 7 },
                { _id: 8, g: "base", v: 9 },
                { _id: 9, g: "one", v: 42 },
                { _id: 10, g: "one", v: "ignored" },
                { _id: 11, g: "one", v: null },
                { _id: 12, g: "none", v: "x" },
                { _id: 13, g: "shift", v: 1e9 + 1 },
                { _id: 14, g: "shift", v: 1e9 + 2 },
                { _id: 15, g: "shift", v: 1e9 + 3 },
                { _id: 16, g: "same", v: 7 },
                { _id: 17, g: "same", v: 7 },
                { _id: 18, g: "ext", v: 1e308 },
                { _id: 19, g: "ext", v: -1e308 },
                { _id: 20, g: "nan", v: NaN },
                { _id: 21, g: "nan", v: 1 },
            ], async (col) => {
                const rows = await col.aggregate([
                    { $group: { _id: "$g", pop: { $stdDevPop: "$v" }, samp: { $stdDevSamp: "$v" } } },
                    { $sort: { _id: 1 } },
                ]);
                const byG = Object.fromEntries(rows.map((r) => [r._id, r]));
                a.expect(Math.abs(byG.base.pop - 2.0) < 1e-12).toBe(true);
                a.expect(Math.abs(byG.base.samp - Math.sqrt(32 / 7)) < 1e-12).toBe(true);
                a.expect(Object.is(byG.one.pop, 0)).toBe(true);
                a.expect(byG.one.samp).toBe(null);
                a.expect(byG.none.pop).toBe(null);
                a.expect(byG.none.samp).toBe(null);
                a.expect(Object.is(byG.same.pop, 0)).toBe(true);
                a.expect(Object.is(byG.same.samp, 0)).toBe(true);
                a.expect(byG.ext.pop).toBe(Infinity);
                a.expect(byG.ext.samp).toBe(Infinity);
                a.expect(Number.isNaN(byG.nan.pop)).toBe(true);
                a.expect(Number.isNaN(byG.nan.samp)).toBe(true);
                a.expect(Math.abs(byG.shift.pop - Math.sqrt(2 / 3)) < 1e-10).toBe(true);
                a.expect(Math.abs(byG.shift.samp - 1.0) < 1e-10).toBe(true);
            });
        });
    });
});

m.run();

// covers: contract dyna:dataframe.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { DataFrame, isDataFrame } from "dyna:dataframe";

const t = suite("dataframe-core-parametric");
const tr = createTracker("dataframe-core");

t.test("DataFrame construction, inspection, export, filtering, masks, and reshape/joins", (a) => {
    const df = new DataFrame({
        id: new Int32Array([1, 2, 3, 4, 5]),
        x: new Float64Array([10, 20, NaN, 40, 50]),
        y: new Float64Array([1, 2, 3, 4, 5]),
        w: new Float64Array([1, 2, 3, 4, 5]),
        bits: new Uint32Array([0b1110, 0b1010, 0b1100, 0b1010, 0b1111]),
        cat: { codes: new Int32Array([0, 1, 0, 1, 0]), values: ["a", "b"] },
    });
    a.eq(isDataFrame(df), true);
    a.eq(isDataFrame({ ROWS: 1 }), false);
    a.eq(df.ROWS, 5);
    a.eq(df.COLS, 6);
    a.deep(df.COLUMNS, ["id", "x", "y", "w", "bits", "cat"]);
    a.eq(df.DTYPES().id, "i32");
    a.eq(df.DTYPES().cat, "str");
    a.eq(df.SCHEMA().length, 6);
    a.eq(df.INFO().rows, 5);
    a.ok(df.MEMORY_USAGE().total > 0);
    a.eq(df.TO_COLUMNS().id.length, 5);
    a.eq(df.TO_RECORDS().length, 5);
    a.ok(JSON.parse(df.TO_JSON()).length === 5);
    a.ok(df.TO_CSV({ escapeFormulas: true }).includes("id,x,y"));

    const fromRec = df.FROM_RECORDS([{ a: 1, b: "x" }, { a: 2, b: "y" }]);
    a.eq(fromRec.ROWS, 2);
    const cp = df.COPY();
    a.eq(cp.ROWS, 5);
    a.deep(df.SELECT(["cat", "id"]).COLUMNS, ["cat", "id"]);
    a.deep(df.DROP_COLUMNS(["bits", "w"]).COLUMNS, ["id", "x", "y", "cat"]);
    a.ok(df.RENAME({ id: "uid" }).COLUMNS.includes("uid"));
    a.eq(df.SLICE(1, 4).ROWS, 3);
    a.eq(df.SAMPLE(3, 42).ROWS, 3);

    const mGt = df.GT("y", 2);
    const mGe = df.GE("y", 2);
    const mLt = df.LT("y", 4);
    const mLe = df.LE("y", 4);
    const mEq = df.EQ("id", 3);
    const mNe = df.NE("id", 3);
    const mBet = df.BETWEEN("y", 2, 4);
    const mNa = df.IS_NA("x");
    const mNotNa = df.NOT_NA("x");
    const mIn = df.ISIN("cat", ["a"]);
    const mDup = df.DROP_DUPLICATES("cat");
    const mDropNa = df.DROP_NA("x");
    a.eq(df.FILTER(mGt).ROWS, 3);
    a.eq(df.MASK(mNotNa, 0).SUM("x"), 120);
    a.eq(df.ALL(mNotNa), false);
    a.eq(df.ANY(mNa), true);
    a.ok(df.BITMASK(mGe) instanceof Uint32Array);
    a.eq(df.BOOL_AND("y"), true);
    a.eq(df.BOOL_OR("id"), true);
    a.eq(typeof df.BOOL_XOR("id"), "boolean");
    a.eq(mEq[2], 1);
    a.eq(mNe[2], 0);
    a.eq(mLt[0], 1);
    a.eq(mLe[3], 1);
    a.eq(mBet[2], 1);
    a.eq(mIn[0], 1);
    a.eq(mDup[0], 1);
    a.eq(mDropNa[2], 0);
    tr.hitN("edge", 32, "DataFrame.core");

    const left = new DataFrame({ k: new Int32Array([1, 2, 3]), lv: new Float64Array([10, 20, 30]) });
    const right = new DataFrame({ k: new Int32Array([2, 3, 4]), rv: new Float64Array([200, 300, 400]) });
    for (const how of ["inner", "left", "right", "outer"]) {
        const j = left.JOIN(right, "k", "k", how);
        a.ok(isDataFrame(j) && j.ROWS >= 2);
        tr.hit("edge", `JOIN.${how}`);
    }
    const asof = left.ASOF_JOIN(right, "k", "k");
    a.eq(asof.ROWS, 3);
    const conc = left.CONCAT(left);
    a.eq(conc.ROWS, 6);

    const tsDf = new DataFrame({ t: new Int32Array([0, 1, 2, 5, 6, 7]), v: new Float64Array([1, 2, 3, 4, 5, 6]) });
    const resamp = tsDf.RESAMPLE("t", 5, "sum");
    a.eq(resamp.ROWS, 2);

    const pivDf = new DataFrame({ idx: ["r1", "r1", "r2"], col: ["c1", "c2", "c1"], val: new Float64Array([1, 2, 3]) });
    const piv = pivDf.PIVOT("idx", "col", "val", "sum");
    a.eq(piv.ROWS, 2);
    const melted = new DataFrame({ id: new Int32Array([1, 2]), a: new Float64Array([10, 20]), b: new Float64Array([30, 40]) }).MELT(["id"], ["a", "b"]);
    a.eq(melted.ROWS, 4);
    tr.hitN("edge", 6, "DataFrame.reshape");
});

t.test("reductions, bitwise, positional, and elementwise arithmetic with { out } sweeps", (a) => {
    const rng = makeRng(5001);
    const iters = sanScale(120, 45);

    for (let i = 0; i < iters; i++) {
        const n = rng.range(4, 24);
        const ax = new Float64Array(n), ay = new Float64Array(n), ai = new Int32Array(n);
        for (let k = 0; k < n; k++) {
            ax[k] = (rng.float() - 0.5) * 20;
            ay[k] = rng.float() * 10 + 1;
            ai[k] = rng.range(1, 255);
        }
        const df = new DataFrame({ x: ax, y: ay, i: ai });

        let sumX = 0, minX = Infinity, maxX = -Infinity, prodY = 1, dotXY = 0, sumI = 0;
        let bAnd = ~0, bOr = 0, bXor = 0;
        for (let k = 0; k < n; k++) {
            sumX += ax[k];
            if (ax[k] < minX) minX = ax[k];
            if (ax[k] > maxX) maxX = ax[k];
            prodY *= ay[k];
            dotXY += ax[k] * ay[k];
            sumI += ai[k];
            bAnd &= ai[k]; bOr |= ai[k]; bXor ^= ai[k];
        }

        a.near(df.SUM("x"), sumX, 1e-9);
        a.near(df.MEAN("x"), sumX / n, 1e-9);
        a.eq(df.MIN("x"), minX);
        a.eq(df.MAX("x"), maxX);
        a.eq(df.COUNT("x"), n);
        a.near(df.PRODUCT("y"), prodY, 1e-7);
        a.near(df.DOT_PRODUCT("x", "y"), dotXY, 1e-8);
        a.eq(df.SUM_CHECKED("i"), sumI);
        a.ok(df.VARIANCE("x") >= 0 && df.STDDEV("x") >= 0 && df.VARIANCE_POP("x") >= 0 && df.STDDEV_POP("x") >= 0);
        a.ok(Number.isFinite(df.SKEW("x")) && Number.isFinite(df.KURTOSIS("x")) && Number.isFinite(df.SKEW_SAMP("x")) && Number.isFinite(df.KURT_SAMP("x")));
        a.ok(Number.isFinite(df.SEM("x")) && df.COUNT_NULLS("x") === 0 && Number.isFinite(df.MEAN_WEIGHTED("x", "y")));
        a.eq(df.DESCRIBE("x").count, n);
        a.ok(df.ENTROPY("i") >= 0 && df.MAD("x") >= 0 && df.MEDIAN_ABSOLUTE_DEVIATION("x") >= 0);

        a.eq(df.BITWISE_AND("i"), bAnd >>> 0);
        a.eq(df.BITWISE_OR("i"), bOr >>> 0);
        a.eq(df.BITWISE_XOR("i"), bXor >>> 0);
        a.eq(df.GROUP_BITMAP("i"), new Set(ai).size);

        a.eq(df.HEAD("x", 2).length, 2);
        a.eq(df.TAIL("x", 2).length, 2);
        a.eq(df.FIRST("x"), ax[0]);
        a.eq(df.LAST("x"), ax[n - 1]);
        a.eq(ax[df.ARG_MIN("x")], minX);
        a.eq(ax[df.ARG_MAX("x")], maxX);

        a.near(df.ABS("x")[0], Math.abs(ax[0]), 1e-12);
        a.eq(df.ROUND("x").length, n);
        a.eq(df.FLOOR("x")[0], Math.floor(ax[0]));
        a.eq(df.CEIL("x")[0], Math.ceil(ax[0]));
        a.near(df.SQRT("y")[0], Math.sqrt(ay[0]), 1e-12);
        a.near(df.LOG("y")[0], Math.log(ay[0]), 1e-12);
        a.near(df.EXP("y")[0], Math.exp(ay[0]), 1e-10);
        a.eq(df.SIGN("x")[0], Math.sign(ax[0]));
        a.eq(df.CLIP("x", -1, 1).length, n);
        a.eq(df.FILL_NA("x", 0).length, n);
        a.near(df.ADD("x", "y")[0], ax[0] + ay[0], 1e-12);
        a.near(df.SUB("x", "y")[0], ax[0] - ay[0], 1e-12);
        a.near(df.MUL("x", 2)[0], ax[0] * 2, 1e-12);
        a.near(df.DIV("x", "y")[0], ax[0] / ay[0], 1e-12);
        a.near(df.POW("y", 2)[0], ay[0] * ay[0], 1e-10);
        a.near(df.RSUB("x", 10)[0], 10 - ax[0], 1e-12);
        a.near(df.RDIV("y", 10)[0], 10 / ay[0], 1e-12);
        a.eq(df.WHERE(df.GT("x", 0), "x", 0)[0], ax[0] > 0 ? ax[0] : 0);

        a.eq(df.ADD("x", 1, { out: "x_plus_1" }), df);
        a.ok(df.COLUMNS.includes("x_plus_1"));
        tr.hitN("random", 4, "DataFrame.ops");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

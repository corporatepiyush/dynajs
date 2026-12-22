// covers: contract dyna:dataframe.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { DataFrame } from "dyna:dataframe";

const t = suite("dataframe-stats-parametric");
const tr = createTracker("dataframe-stats");

t.test("group-by, array aggs, json aggs, sorting, ranking, frequency, and sketches", (a) => {
    const df = new DataFrame({
        g: ["a", "b", "a", "b", "a", "b"],
        gi: new Int32Array([0, 1, 0, 1, 0, 1]),
        v: new Float64Array([10, 20, 30, 40, 10, 20]),
        vi: new Int32Array([7, 3, 5, 1, 7, 3]),
        pos: new Int32Array([0, 1, 2, 3, 4, 5]),
        w: new Float64Array([1, 2, 1, 2, 1, 2]),
    });

    a.deep(Array.from(df.GROUP_BY_SUM("g", "v").values), [50, 80]);
    a.near(df.GROUP_BY_MEAN("g", "v").values[0], 50 / 3, 1e-12);
    a.deep(Array.from(df.GROUP_BY_MIN("g", "v").values), [10, 20]);
    a.deep(Array.from(df.GROUP_BY_MAX("g", "v").values), [30, 40]);
    a.deep(Array.from(df.GROUP_BY_COUNT("g").values), [3, 3]);
    const agg = df.GROUP_BY_AGG("g", "v", ["sum", "mean", "count", "min", "max"]);
    a.deep(Array.from(agg.sum), [50, 80]);
    a.deep(Array.from(df.SUM_MAP("g", "v").values), [50, 80]);
    a.deep(Array.from(df.MIN_MAP("g", "v").values), [10, 20]);
    a.deep(Array.from(df.MAX_MAP("g", "v").values), [30, 40]);

    a.eq(df.GROUP_BIT_AND("gi", "vi").values[0], 7 & 5 & 7);
    a.eq(df.GROUP_BIT_OR("gi", "vi").values[0], 7 | 5 | 7);
    a.eq(df.GROUP_BIT_XOR("gi", "vi").values[0], 7 ^ 5 ^ 7);

    a.eq(df.GROUP_ARRAY("g", "v").values[0].length, 3);
    a.eq(df.GROUP_UNIQ_ARRAY("g", "v").values[0].length, 2);
    a.eq(df.GROUP_ARRAY_MOVING_SUM("g", "v", 2).values[0].length, 3);
    a.eq(df.GROUP_ARRAY_MOVING_AVG("g", "v", 2).values[0].length, 3);
    a.deep(Array.from(df.GROUP_ARRAY_SORTED("g", "v").values[0]), [10, 10, 30]);
    a.eq(df.GROUP_ARRAY_LAST("g", "v", 2).values[0].length, 2);
    a.eq(df.GROUP_ARRAY_SAMPLE("g", "v", 2).values[0].length, 2);
    a.eq(df.GROUP_ARRAY_INTERSECT("g", "v").length, 0);
    a.eq(df.GROUP_ARRAY_INSERT_AT("v", "pos", 6, 0).length, 6);
    a.eq(df.GROUP_CONCAT("g", ","), "a,b,a,b,a,b");

    a.deep(JSON.parse(df.JSON_AGG("g", "v")), { a: [10, 30, 10], b: [20, 40, 20] });
    a.deep(JSON.parse(df.JSON_OBJECT_AGG("g", "v")), { a: 10, b: 20 });
    a.deep(JSON.parse(df.JSON_AGG_STRICT("g", "v")), { a: [10, 30, 10], b: [20, 40, 20] });
    a.deep(JSON.parse(df.JSON_OBJECT_AGG_STRICT("g", "v")), { a: 10, b: 20 });

    a.deep(Array.from(df.SORT("v")), [10, 10, 20, 20, 30, 40]);
    a.eq(df.ARG_SORT("v").length, 6);
    a.eq(df.RANK("v").length, 6);
    a.eq(df.DENSE_RANK("v").length, 6);
    a.eq(df.PERCENT_RANK("v").length, 6);
    a.eq(df.NTILE("v", 3).length, 6);
    a.deep(Array.from(df.N_LARGEST("v", 2)), [40, 30]);
    a.deep(Array.from(df.N_SMALLEST("v", 2)), [10, 10]);
    a.eq(df.UNIQUE("v").length, 4);
    a.eq(df.N_UNIQUE("v"), 4);
    a.eq(df.UNIQ_UP_TO("v", 2), 3);
    a.eq(df.VALUE_COUNTS("v").keys.length, 4);
    a.eq(df.TOP_K("v", 2).keys.length, 2);
    a.ok(df.MODE("v") === 10 || df.MODE("v") === 20);
    a.ok(df.APPROX_COUNT_DISTINCT("v") >= 3);
    a.eq(df.APPROX_TOP_K("v", 2).keys.length, 2);
    a.eq(df.APPROX_TOP_SUM("v", "w", 2).keys.length, 2);
    a.eq(df.TOP_K_WEIGHTED("v", "w", 2).keys.length, 2);
    a.eq(df.ANY_HEAVY("v"), undefined);
    a.ok(df.APPROX_SIMILARITY("v", "v") >= 0.9);
    tr.hitN("edge", 44, "DataFrame.groupSortRank");
});

t.test("quantiles, histograms, scans, rolling, pairwise, regression, time-decayed, ranges", (a) => {
    const rng = makeRng(5002);
    const iters = sanScale(120, 45);

    for (let i = 0; i < iters; i++) {
        const n = rng.range(6, 20);
        const x = new Float64Array(n), y = new Float64Array(n), tcol = new Float64Array(n);
        const lo = new Float64Array(n), hi = new Float64Array(n), w = new Float64Array(n);
        for (let k = 0; k < n; k++) {
            x[k] = k + 1 + rng.float() * 0.5;
            y[k] = 2 * x[k] + 3 + (rng.float() - 0.5) * 0.1;
            tcol[k] = k * 10;
            lo[k] = k;
            hi[k] = k + 2;
            w[k] = 1 + rng.int(3);
        }
        const df = new DataFrame({ x, y, t: tcol, lo, hi, w });

        const q50 = df.QUANTILE("x", 0.5);
        a.near(q50, df.MEDIAN("x"), 1e-12);
        a.near(q50, df.PERCENTILE_CONT("x", 0.5), 1e-12);
        a.ok(Number.isFinite(df.PERCENTILE_DISC("x", 0.5)));
        a.ok(df.QUANTILE_EXACT_LOW("x", 0.5) <= df.QUANTILE_EXACT_HIGH("x", 0.5));
        a.eq(df.QUANTILES("x", [0.25, 0.5, 0.75]).length, 3);
        a.eq(df.QUANTILES_TDIGEST("x", [0.25, 0.75]).length, 2);
        a.ok(Number.isFinite(df.APPROX_PERCENTILE("x", 0.5)));
        a.ok(Number.isFinite(df.QUANTILE_EXACT_WEIGHTED("x", "w", 0.5)));
        a.ok(Number.isFinite(df.QUANTILE_TDIGEST_WEIGHTED("x", "w", 0.5)));
        const hist = df.HISTOGRAM("x", 4);
        a.eq(hist.edges.length, 5);
        a.eq(hist.counts.length, 4);
        a.near(df.HISTOGRAM_NORMALIZED("x", 4).counts.reduce((p, c) => p + c, 0), 1, 1e-9);

        a.near(df.CUM_SUM("x")[n - 1], df.SUM("x"), 1e-9);
        a.eq(df.CUM_PROD("x").length, n);
        a.eq(df.CUM_MAX("x")[n - 1], df.MAX("x"));
        a.eq(df.CUM_MIN("x")[n - 1], df.MIN("x"));
        a.ok(Number.isNaN(df.SHIFT("x", 1)[0]));
        a.ok(Number.isNaN(df.DIFF("x", 1)[0]));
        a.eq(df.ROLLING_SUM("x", 3).length, n);
        a.eq(df.ROLLING_MEAN("x", 3).length, n);
        a.eq(df.ROLLING_MIN("x", 3).length, n);
        a.eq(df.ROLLING_MAX("x", 3).length, n);
        a.eq(df.ROLLING_VAR("x", 3).length, n);
        a.eq(df.ROLLING_STD("x", 3).length, n);
        a.eq(df.EMA("x", 0.3).length, n);
        a.eq(df.PCT_CHANGE("x", 1).length, n);
        a.eq(df.ZSCORE("x").length, n);
        a.ok(df.DELTA_SUM("x") >= 0);
        a.ok(df.DELTA_SUM_TIMESTAMP("x", "t") >= 0);

        a.ok(df.COV_POP("x", "y") > 0 && df.COV_SAMP("x", "y") > 0);
        a.near(df.CORR("x", "y"), 1, 0.05);
        a.near(df.REGR_SLOPE("y", "x"), 2, 0.2);
        a.near(df.REGR_INTERCEPT("y", "x"), 3, 1.0);
        a.ok(df.REGR_R2("y", "x") > 0.9);
        a.near(df.REGR_AVG_X("y", "x"), df.MEAN("x"), 1e-9);
        a.near(df.REGR_AVG_Y("y", "x"), df.MEAN("y"), 1e-9);
        a.eq(df.REGR_COUNT("x", "y"), n);
        a.ok(df.REGR_SXX("y", "x") > 0 && df.REGR_SYY("y", "x") > 0 && df.REGR_SXY("y", "x") > 0);
        a.ok(df.RANK_CORR("x", "y") > 0.9);
        a.eq(df.CORR_MATRIX(["x", "y"]).n, 2);
        a.eq(df.COV_MATRIX(["x", "y"]).n, 2);
        a.ok(Number.isFinite(df.RATE("x", "t")) && Number.isFinite(df.IRATE("x", "t")));
        a.ok(Number.isFinite(df.BOUNDING_RATIO("x", "y")));
        a.ok(Number.isFinite(df.EXPONENTIAL_TIME_DECAYED_AVG("x", "t", 10)));
        a.ok(Number.isFinite(df.EXPONENTIAL_TIME_DECAYED_SUM("x", "t", 10)));
        a.ok(Number.isFinite(df.EXPONENTIAL_TIME_DECAYED_COUNT("x", "t", 10)));
        a.ok(Number.isFinite(df.EXPONENTIAL_TIME_DECAYED_MAX("x", "t", 10)));
        const rAgg = df.RANGE_AGG("lo", "hi");
        a.eq(rAgg.starts.length, 1);
        a.eq(rAgg.starts[0], 0);
        a.eq(rAgg.ends[0], n + 1);
        df.RANGE_INTERSECT_AGG("lo", "hi");
        tr.hitN("random", 4, "DataFrame.statsSweep");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

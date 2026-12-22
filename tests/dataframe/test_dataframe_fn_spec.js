// covers: contract dyna:dataframe.* -- function-level spec for DataFrame verbs, masks, groups, windows, stats, joins
import { describeModule, gen, verify } from "dyna:test";
import { DataFrame, isDataFrame } from "dyna:dataframe";

const m = describeModule("dyna:dataframe");

function close(a, b, rtol = 1e-8, atol = 1e-8) {
    if (Number.isNaN(a) && Number.isNaN(b)) return true;
    if (a === b) return true;
    return Math.abs(a - b) <= atol + rtol * Math.max(Math.abs(a), Math.abs(b));
}

function makeBaseFrame() {
    return new DataFrame({
        x: new Float64Array([1, 2, 3, 4, 5, 6]),
        y: new Float64Array([2, 4, 6, 8, 10, 12]),
        i: new Int32Array([10, 20, 30, 40, 50, 60]),
        g: ["a", "b", "a", "b", "a", "c"],
        gid: new Int32Array([0, 1, 0, 1, 0, 2]),
    });
}

m.fn("isDataFrame", (t) => {
    t.it("returns true only for genuine DataFrame instances", (a) => {
        const df = makeBaseFrame();
        a.expect(isDataFrame(df)).toBe(true);
        a.expect(isDataFrame({})).toBe(false);
        a.expect(isDataFrame(null)).toBe(false);
        a.expect(isDataFrame({ ROWS: 1, COLS: 1, COLUMNS: ["x"] })).toBe(false);
    });
});

m.cls("DataFrame", (c) => {
    c.fn("constructor", (t) => {
        t.it("supports TypedArrays, string arrays, dictionary columns, and zero-copy aliasing", (a) => {
            const buf = new Float64Array([1, 2, 3]);
            const df = new DataFrame({
                f64: buf,
                i32: new Int32Array([4, 5, 6]),
                u8: new Uint8Array([1, 2, 3]),
                str: ["x", "y", "z"],
                dict: { codes: new Int32Array([0, 1, 0]), values: ["cat", "dog"] },
            });
            a.expect(df.ROWS).toBe(3);
            a.expect(df.COLS).toBe(5);
            a.expect(df.COLUMNS).toEqual(["f64", "i32", "u8", "str", "dict"]);
            a.expect(df.DTYPES()).toEqual({ f64: "f64", i32: "i32", u8: "u8", str: "str", dict: "str" });

            buf[0] = 10;
            a.expect(df.FIRST("f64")).toBe(10);

            a.expect(() => new DataFrame({
                a: new Float64Array([1, 2]),
                b: new Float64Array([1, 2, 3]),
            })).toThrow(RangeError);
            a.expect(() => new DataFrame({
                d: { codes: new Int32Array([0, 5]), values: ["a", "b"] },
            })).toThrow(RangeError);
            verify.hostileArgs(a, (x) => new DataFrame(x));
        });
    });

    c.fn("metadata_and_io", (t) => {
        t.it("covers DTYPES, SCHEMA, INFO, MEMORY_USAGE, TO_COLUMNS, TO_RECORDS, TO_JSON, TO_CSV, FROM_RECORDS, COPY", (a) => {
            const df = makeBaseFrame();
            a.expect(df.SCHEMA()).toHaveLength(5);
            a.expect(df.SCHEMA()[0]).toEqual({ name: "x", type: "f64" });

            const info = df.INFO();
            a.expect(info.rows).toBe(6);
            a.expect(info.cols).toBe(5);
            a.expect(info.total_bytes).toBeGreaterThan(0);

            const mem = df.MEMORY_USAGE();
            a.expect(mem.total).toBeGreaterThan(0);
            a.expect(mem.columns.x).toBe(48);

            const cols = df.TO_COLUMNS();
            a.expect(cols.x).toBeInstanceOf(Float64Array);
            a.expect(cols.g).toEqual(["a", "b", "a", "b", "a", "c"]);

            const recs = df.TO_RECORDS();
            a.expect(recs).toHaveLength(6);
            a.expect(recs[0]).toEqual({ x: 1, y: 2, i: 10, g: "a", gid: 0 });

            const jsonStr = df.TO_JSON();
            a.expect(jsonStr).toBeValidJSON();
            a.expect(JSON.parse(jsonStr)).toEqual(recs);

            const dfFormula = new DataFrame({
                v: new Float64Array([1, NaN]),
                s: ["=1+1", "ok"],
            });
            const csvPlain = dfFormula.TO_CSV();
            a.expect(csvPlain).toContain("=1+1");
            const csvEsc = dfFormula.TO_CSV({ escapeFormulas: true });
            a.expect(csvEsc).toContain("'=1+1");

            const rebuilt = df.FROM_RECORDS(recs);
            a.expect(rebuilt.ROWS).toBe(6);
            a.expect(rebuilt.SUM("x")).toBe(21);
            a.expect(() => df.FROM_RECORDS([])).toThrow(RangeError);

            const cp = df.COPY();
            a.expect(cp.ROWS).toBe(6);
            a.expect(cp.TO_RECORDS()).toEqual(recs);
        });
    });

    c.fn("selection_and_filtering", (t) => {
        t.it("covers SELECT, DROP_COLUMNS, RENAME, FILTER, SLICE, SAMPLE, ISIN, MASK", (a) => {
            const df = makeBaseFrame();
            const sel = df.SELECT(["g", "x"]);
            a.expect(sel.COLUMNS).toEqual(["g", "x"]);

            const dropped = df.DROP_COLUMNS(["i", "gid"]);
            a.expect(dropped.COLUMNS).toEqual(["x", "y", "g"]);

            const ren = sel.RENAME({ g: "group", x: "val" });
            a.expect(ren.COLUMNS).toEqual(["group", "val"]);

            const mGt3 = df.GT("x", 3);
            const filt = df.FILTER(mGt3);
            a.expect(filt.ROWS).toBe(3);
            a.expect(filt.SUM("x")).toBe(15);

            const sl = df.SLICE(1, -1);
            a.expect(sl.ROWS).toBe(4);
            a.expect(sl.FIRST("x")).toBe(2);
            a.expect(sl.LAST("x")).toBe(5);

            const smp1 = df.SAMPLE(3, 42);
            const smp2 = df.SAMPLE(3, 42);
            a.expect(smp1.ROWS).toBe(3);
            a.expect(smp1.TO_RECORDS()).toEqual(smp2.TO_RECORDS());

            const inMask = df.ISIN("g", ["a", "c"]);
            a.expect(Array.from(inMask)).toEqual([1, 0, 1, 0, 1, 1]);

            const masked = df.SELECT(["x"]).MASK(inMask, -1);
            a.expect(masked.TO_COLUMNS().x).toBeAllClose([1, -1, 3, -1, 5, 6], 1e-12, 1e-12);
        });
    });

    c.fn("reductions", (t) => {
        t.it("matches JS reference differentially for SUM, MEAN, VARIANCE, STDDEV", (a) => {
            const arrGen = gen.array(gen.float(-50, 50), { min: 3, max: 50 });
            verify.differential(a, {
                gen: arrGen,
                trials: 50,
                seed: 501,
                impl: (xs) => {
                    const f = new DataFrame({ v: new Float64Array(xs) });
                    return [f.SUM("v"), f.MEAN("v"), f.VARIANCE("v"), f.STDDEV("v")];
                },
                oracle: (xs) => {
                    let s = 0;
                    for (const v of xs) s += v;
                    const mu = s / xs.length;
                    let s2 = 0;
                    for (const v of xs) s2 += (v - mu) * (v - mu);
                    const vr = s2 / (xs.length - 1);
                    return [s, mu, vr, Math.sqrt(vr)];
                },
                compare: (got, want) => got.every((v, i) => close(v, want[i], 1e-9, 1e-9)),
            });
        });

        t.it("covers MIN, MAX, COUNT, PRODUCT, DOT_PRODUCT, VARIANCE_POP, STDDEV_POP, SKEW, KURTOSIS, SKEW_SAMP, KURT_SAMP, SEM, COUNT_NULLS, MEAN_WEIGHTED, SUM_CHECKED, DESCRIBE, ENTROPY, MAD, MEDIAN_ABSOLUTE_DEVIATION", (a) => {
            const df = new DataFrame({
                x: new Float64Array([1, 2, 3, 4, 5]),
                w: new Float64Array([1, 1, 2, 1, 1]),
                n: new Float64Array([1, NaN, 3, NaN, 5]),
                k: new Int32Array([10, 20, 30, 40, 50]),
            });
            a.expect(df.MIN("x")).toBe(1);
            a.expect(df.MAX("x")).toBe(5);
            a.expect(df.COUNT("x")).toBe(5);
            a.expect(df.PRODUCT("x")).toBe(120);
            a.expect(df.DOT_PRODUCT("x", "w")).toBe(18);
            a.expect(df.VARIANCE_POP("x")).toBeCloseTo(2, 12);
            a.expect(df.STDDEV_POP("x")).toBeCloseTo(Math.SQRT2, 12);
            a.expect(df.SKEW("x")).toBeCloseTo(0, 12);
            a.expect(df.SKEW_SAMP("x")).toBeCloseTo(0, 12);
            a.expect(Number.isFinite(df.KURTOSIS("x"))).toBe(true);
            a.expect(Number.isFinite(df.KURT_SAMP("x"))).toBe(true);
            a.expect(df.SEM("x")).toBeCloseTo(df.STDDEV("x") / Math.sqrt(5), 12);
            a.expect(df.COUNT_NULLS("n")).toBe(2);
            a.expect(df.MEAN_WEIGHTED("x", "w")).toBeCloseTo(18 / 6, 12);
            a.expect(df.SUM_CHECKED("k")).toBe(150);
            a.expect(() => df.SUM_CHECKED("x")).toThrow(TypeError);

            const desc = df.DESCRIBE("x");
            a.expect(desc.count).toBe(5);
            a.expect(desc.sum).toBe(15);
            a.expect(desc.mean).toBe(3);
            a.expect(desc.min).toBe(1);
            a.expect(desc.max).toBe(5);

            a.expect(df.ENTROPY("x")).toBeCloseTo(Math.log2(5), 10);
            a.expect(df.MAD("x")).toBeCloseTo(1.2, 12);
            a.expect(df.MEDIAN_ABSOLUTE_DEVIATION("x")).toBeCloseTo(1, 12);
        });
    });

    c.fn("bitwise", (t) => {
        t.it("covers BITWISE_AND, BITWISE_OR, BITWISE_XOR, GROUP_BIT_AND, GROUP_BIT_OR, GROUP_BIT_XOR, GROUP_BITMAP", (a) => {
            const df = new DataFrame({
                g: ["a", "a", "b", "b"],
                v: new Int32Array([0b1101, 0b1011, 0b0110, 0b0011]),
            });
            a.expect(df.BITWISE_AND("v")).toBe(0b0000);
            a.expect(df.BITWISE_OR("v")).toBe(0b1111);
            a.expect(df.BITWISE_XOR("v")).toBe(0b1101 ^ 0b1011 ^ 0b0110 ^ 0b0011);
            a.expect(df.GROUP_BITMAP("v")).toBe(4);

            const gand = df.GROUP_BIT_AND("g", "v");
            const gor = df.GROUP_BIT_OR("g", "v");
            const gxor = df.GROUP_BIT_XOR("g", "v");
            a.expect(gand.keys).toEqual(["a", "b"]);
            a.expect(Array.from(gand.values)).toEqual([0b1001, 0b0010]);
            a.expect(Array.from(gor.values)).toEqual([0b1111, 0b0111]);
            a.expect(Array.from(gxor.values)).toEqual([0b1101 ^ 0b1011, 0b0110 ^ 0b0011]);
        });
    });

    c.fn("positional_and_predicates", (t) => {
        t.it("covers HEAD, TAIL, FIRST, LAST, ARG_MIN, ARG_MAX, GT, GE, LT, LE, EQ, NE, BETWEEN, IS_NA, NOT_NA, ALL, ANY, BITMASK, BOOL_AND, BOOL_OR, BOOL_XOR, DROP_DUPLICATES, DROP_NA", (a) => {
            const df = new DataFrame({
                x: new Float64Array([3, 1, NaN, 1, 5, 0]),
                b: new Int32Array([1, 1, 0, 1, 1, 0]),
            });
            a.expect(df.HEAD("x", 2)).toBeAllClose([3, 1], 1e-12, 1e-12);
            a.expect(df.TAIL("x", 2)).toBeAllClose([5, 0], 1e-12, 1e-12);
            a.expect(df.FIRST("x")).toBe(3);
            a.expect(df.LAST("x")).toBe(0);
            a.expect(df.ARG_MIN("x")).toBe(5);
            a.expect(df.ARG_MAX("x")).toBe(4);

            a.expect(Array.from(df.GT("x", 1))).toEqual([1, 0, 0, 0, 1, 0]);
            a.expect(Array.from(df.GE("x", 1))).toEqual([1, 1, 0, 1, 1, 0]);
            a.expect(Array.from(df.LT("x", 3))).toEqual([0, 1, 0, 1, 0, 1]);
            a.expect(Array.from(df.LE("x", 3))).toEqual([1, 1, 0, 1, 0, 1]);
            a.expect(Array.from(df.EQ("x", 1))).toEqual([0, 1, 0, 1, 0, 0]);
            a.expect(Array.from(df.NE("x", 1))).toEqual([1, 0, 1, 0, 1, 1]);
            a.expect(Array.from(df.BETWEEN("x", 1, 3))).toEqual([1, 1, 0, 1, 0, 0]);
            a.expect(Array.from(df.IS_NA("x"))).toEqual([0, 0, 1, 0, 0, 0]);
            const notNa = df.NOT_NA("x");
            a.expect(Array.from(notNa)).toEqual([1, 1, 0, 1, 1, 1]);
            a.expect(df.ALL(notNa)).toBe(false);
            a.expect(df.ANY(notNa)).toBe(true);
            a.expect(df.BITMASK(notNa)[0]).toBe(0b111011);

            a.expect(df.BOOL_AND("b")).toBe(false);
            a.expect(df.BOOL_OR("b")).toBe(true);
            a.expect(df.BOOL_XOR("b")).toBe(false);

            const dd = df.DROP_DUPLICATES("x", notNa);
            a.expect(dd[1]).toBe(1);
            a.expect(dd[3]).toBe(0);

            const dna = df.DROP_NA("x");
            a.expect(Array.from(dna)).toEqual([1, 1, 0, 1, 1, 1]);
        });
    });

    c.fn("elementwise", (t) => {
        t.it("covers ABS, ROUND, FLOOR, CEIL, SQRT, LOG, EXP, SIGN, CLIP, FILL_NA, ADD, SUB, MUL, DIV, POW, RSUB, RDIV, WHERE and { out }", (a) => {
            const df = new DataFrame({
                x: new Float64Array([-2.6, 0, 1.4, 4]),
                y: new Float64Array([2, 2, 2, 2]),
                n: new Float64Array([1, NaN, 3, NaN]),
            });
            a.expect(df.ABS("x")).toBeAllClose([2.6, 0, 1.4, 4], 1e-12, 1e-12);
            a.expect(df.ROUND("x")).toBeAllClose([-3, 0, 1, 4], 1e-12, 1e-12);
            a.expect(df.FLOOR("x")).toBeAllClose([-3, 0, 1, 4], 1e-12, 1e-12);
            a.expect(df.CEIL("x")).toBeAllClose([-2, 0, 2, 4], 1e-12, 1e-12);
            a.expect(df.SQRT("y")).toBeAllClose([Math.SQRT2, Math.SQRT2, Math.SQRT2, Math.SQRT2], 1e-12, 1e-12);
            a.expect(df.LOG("y")).toBeAllClose([Math.LN2, Math.LN2, Math.LN2, Math.LN2], 1e-12, 1e-12);
            a.expect(df.EXP("y")).toBeAllClose([Math.exp(2), Math.exp(2), Math.exp(2), Math.exp(2)], 1e-12, 1e-12);
            a.expect(df.SIGN("x")).toBeAllClose([-1, 0, 1, 1], 1e-12, 1e-12);
            a.expect(df.CLIP("x", -1, 2)).toBeAllClose([-1, 0, 1.4, 2], 1e-12, 1e-12);
            a.expect(df.FILL_NA("n", 9)).toBeAllClose([1, 9, 3, 9], 1e-12, 1e-12);

            a.expect(df.ADD("x", "y")).toBeAllClose([-0.6, 2, 3.4, 6], 1e-12, 1e-12);
            a.expect(df.SUB("x", 1)).toBeAllClose([-3.6, -1, 0.4, 3], 1e-12, 1e-12);
            a.expect(df.MUL("x", "y")).toBeAllClose([-5.2, 0, 2.8, 8], 1e-12, 1e-12);
            a.expect(df.DIV("x", 2)).toBeAllClose([-1.3, 0, 0.7, 2], 1e-12, 1e-12);
            a.expect(df.POW("y", 3)).toBeAllClose([8, 8, 8, 8], 1e-12, 1e-12);
            a.expect(df.RSUB("y", 10)).toBeAllClose([8, 8, 8, 8], 1e-12, 1e-12);
            a.expect(df.RDIV("y", 10)).toBeAllClose([5, 5, 5, 5], 1e-12, 1e-12);

            const mask = df.GT("x", 0);
            a.expect(df.WHERE(mask, "x", -99)).toBeAllClose([-99, -99, 1.4, 4], 1e-12, 1e-12);

            const ret = df.ABS("x", { out: "abs_x" }).ADD("abs_x", 1, { out: "abs_x" });
            a.expect(ret).toBe(df);
            a.expect(df.COLUMNS).toContain("abs_x");
            a.expect(df.TO_COLUMNS().abs_x).toBeAllClose([3.6, 1, 2.4, 5], 1e-12, 1e-12);
        });
    });

    c.fn("grouping", (t) => {
        t.it("covers GROUP_BY_*, GROUP_BY_AGG, *_MAP, GROUP_ARRAY*, GROUP_CONCAT, JSON_AGG*, JSON_OBJECT_AGG*", (a) => {
            const df = new DataFrame({
                g: ["a", "b", "a", "b", "a"],
                v: new Float64Array([10, 20, 30, 10, 10]),
                pos: new Int32Array([0, 2, 1, 3, 0]),
            });
            const gs = df.GROUP_BY_SUM("g", "v");
            a.expect(gs.keys).toEqual(["a", "b"]);
            a.expect(gs.values).toBeAllClose([50, 30], 1e-12, 1e-12);
            a.expect(df.SUM_MAP("g", "v").values).toBeAllClose([50, 30], 1e-12, 1e-12);
            a.expect(df.GROUP_BY_MEAN("g", "v").values).toBeAllClose([50 / 3, 15], 1e-12, 1e-12);
            a.expect(df.GROUP_BY_MIN("g", "v").values).toBeAllClose([10, 10], 1e-12, 1e-12);
            a.expect(df.MIN_MAP("g", "v").values).toBeAllClose([10, 10], 1e-12, 1e-12);
            a.expect(df.GROUP_BY_MAX("g", "v").values).toBeAllClose([30, 20], 1e-12, 1e-12);
            a.expect(df.MAX_MAP("g", "v").values).toBeAllClose([30, 20], 1e-12, 1e-12);
            a.expect(df.GROUP_BY_COUNT("g").values).toBeAllClose([3, 2], 1e-12, 1e-12);

            const agg = df.GROUP_BY_AGG("g", "v", ["sum", "mean", "count", "min", "max"]);
            a.expect(agg.sum).toBeAllClose([50, 30], 1e-12, 1e-12);
            a.expect(agg.count).toBeAllClose([3, 2], 1e-12, 1e-12);
            a.expect(() => df.GROUP_BY_AGG("g", "v", ["sum", "sum"])).toThrow(TypeError);

            const ga = df.GROUP_ARRAY("g", "v");
            a.expect(ga.values[0]).toBeAllClose([10, 30, 10], 1e-12, 1e-12);
            a.expect(df.GROUP_UNIQ_ARRAY("g", "v").values[0]).toBeAllClose([10, 30], 1e-12, 1e-12);
            a.expect(df.GROUP_ARRAY_MOVING_SUM("g", "v", 2).values[0]).toBeAllClose([10, 40, 40], 1e-12, 1e-12);
            a.expect(df.GROUP_ARRAY_MOVING_AVG("g", "v", 2).values[0]).toBeAllClose([10, 20, 20], 1e-12, 1e-12);
            a.expect(df.GROUP_ARRAY_SORTED("g", "v").values[0]).toBeAllClose([10, 10, 30], 1e-12, 1e-12);
            a.expect(df.GROUP_ARRAY_LAST("g", "v", 2).values[0]).toBeAllClose([30, 10], 1e-12, 1e-12);
            a.expect(df.GROUP_ARRAY_SAMPLE("g", "v", 2).values[0]).toBeAllClose([10, 30], 1e-12, 1e-12);
            a.expect(df.GROUP_ARRAY_INTERSECT("g", "v")).toBeAllClose([10], 1e-12, 1e-12);

            const ins = df.GROUP_ARRAY_INSERT_AT("v", "pos", 4, -1);
            a.expect(ins).toBeAllClose([10, 30, 20, 10], 1e-12, 1e-12);

            a.expect(df.GROUP_CONCAT("g", ",")).toBe("a,b,a,b,a");

            const jAgg = JSON.parse(df.JSON_AGG("g", "v"));
            a.expect(jAgg.a).toEqual([10, 30, 10]);
            const jObj = JSON.parse(df.JSON_OBJECT_AGG("g", "v"));
            a.expect(jObj.b).toBe(10);
            a.expect(JSON.parse(df.JSON_AGG_STRICT("g", "v")).b).toEqual([20, 10]);
            a.expect(JSON.parse(df.JSON_OBJECT_AGG_STRICT("g", "v")).a).toBe(10);
        });
    });

    c.fn("ordering_and_frequency", (t) => {
        t.it("covers SORT, ARG_SORT, RANK, DENSE_RANK, PERCENT_RANK, NTILE, N_LARGEST, N_SMALLEST, UNIQUE, N_UNIQUE, UNIQ_UP_TO, VALUE_COUNTS, TOP_K, MODE, APPROX_*, TOP_K_WEIGHTED, ANY_HEAVY", (a) => {
            const df = new DataFrame({
                x: new Float64Array([30, 10, 20, 10, 10, 40]),
                w: new Float64Array([1, 2, 1, 2, 2, 1]),
                y: new Float64Array([10, 20, 30, 10, 50, 40]),
            });
            a.expect(df.SORT("x")).toBeAllClose([10, 10, 10, 20, 30, 40], 1e-12, 1e-12);
            a.expect(Array.from(df.ARG_SORT("x"))).toEqual([1, 3, 4, 2, 0, 5]);
            a.expect(df.RANK("x")).toBeAllClose([5, 2, 4, 2, 2, 6], 1e-12, 1e-12);
            a.expect(df.DENSE_RANK("x")).toBeAllClose([3, 1, 2, 1, 1, 4], 1e-12, 1e-12);
            a.expect(df.PERCENT_RANK("x")[1]).toBeCloseTo(0, 12);
            a.expect(df.NTILE("x", 3)).toHaveLength(6);
            a.expect(df.N_LARGEST("x", 2)).toBeAllClose([40, 30], 1e-12, 1e-12);
            a.expect(df.N_SMALLEST("x", 2)).toBeAllClose([10, 10], 1e-12, 1e-12);
            a.expect(df.UNIQUE("x")).toBeAllClose([30, 10, 20, 40], 1e-12, 1e-12);
            a.expect(df.N_UNIQUE("x")).toBe(4);
            a.expect(df.UNIQ_UP_TO("x", 3)).toBe(4);
            a.expect(df.UNIQ_UP_TO("x", 10)).toBe(4);
            a.expect(df.VALUE_COUNTS("x").keys).toContain(10);
            a.expect(df.TOP_K("x", 1).keys).toEqual([10]);
            a.expect(df.MODE("x")).toBe(10);
            a.expect(df.APPROX_COUNT_DISTINCT("x")).toBeBetween(3, 5);
            a.expect(df.APPROX_TOP_K("x", 2).keys).toContain(10);
            a.expect(df.APPROX_TOP_SUM("x", "w", 1).keys).toEqual([10]);
            a.expect(df.TOP_K_WEIGHTED("x", "w", 1).keys).toEqual([10]);
            a.expect(df.ANY_HEAVY("x", "w")).toBe(10);
            a.expect(df.APPROX_SIMILARITY("x", "y")).toBeBetween(0, 1);
        });
    });

    c.fn("quantiles_and_histograms", (t) => {
        t.it("covers QUANTILE, PERCENTILE_CONT, PERCENTILE_DISC, MEDIAN, QUANTILE_EXACT_LOW/HIGH, QUANTILES, QUANTILES_TDIGEST, APPROX_PERCENTILE, QUANTILE_*_WEIGHTED, HISTOGRAM*", (a) => {
            const df = new DataFrame({
                x: new Float64Array([10, 20, 30, 40, 50]),
                w: new Float64Array([1, 1, 1, 1, 1]),
            });
            a.expect(df.QUANTILE("x", 0.5)).toBe(30);
            a.expect(df.PERCENTILE_CONT("x", 0.25)).toBe(20);
            a.expect(df.PERCENTILE_DISC("x", 0.5)).toBe(30);
            a.expect(df.MEDIAN("x")).toBe(30);
            a.expect(df.QUANTILE_EXACT_LOW("x", 0.5)).toBe(30);
            a.expect(df.QUANTILE_EXACT_HIGH("x", 0.5)).toBe(30);
            a.expect(df.QUANTILES("x", [0, 0.5, 1])).toBeAllClose([10, 30, 50], 1e-12, 1e-12);
            a.expect(df.QUANTILES_TDIGEST("x", [0.5])[0]).toBeBetween(20, 40);
            a.expect(df.APPROX_PERCENTILE("x", 0.5)).toBeBetween(20, 40);
            a.expect(df.QUANTILE_EXACT_WEIGHTED("x", "w", 0.5)).toBe(30);
            a.expect(df.QUANTILE_TDIGEST_WEIGHTED("x", "w", 0.5)).toBeBetween(20, 40);

            const h = df.HISTOGRAM("x", 4);
            a.expect(h.edges).toHaveLength(5);
            a.expect(h.counts).toHaveLength(4);
            let totalCount = 0;
            for (const cVal of h.counts) totalCount += cVal;
            a.expect(totalCount).toBe(5);

            const hn = df.HISTOGRAM_NORMALIZED("x", 4);
            let totalNorm = 0;
            for (const cVal of hn.counts) totalNorm += cVal;
            a.expect(totalNorm).toBeCloseTo(1, 12);
        });
    });

    c.fn("scans_and_windows", (t) => {
        t.it("covers CUM_*, SHIFT, DIFF, ROLLING_*, EMA, PCT_CHANGE, ZSCORE, DELTA_SUM, DELTA_SUM_TIMESTAMP", (a) => {
            const df = new DataFrame({
                x: new Float64Array([1, 2, 4, 8, 4]),
                t: new Float64Array([10, 20, 30, 40, 50]),
            });
            a.expect(df.CUM_SUM("x")).toBeAllClose([1, 3, 7, 15, 19], 1e-12, 1e-12);
            a.expect(df.CUM_PROD("x")).toBeAllClose([1, 2, 8, 64, 256], 1e-12, 1e-12);
            a.expect(df.CUM_MAX("x")).toBeAllClose([1, 2, 4, 8, 8], 1e-12, 1e-12);
            a.expect(df.CUM_MIN("x")).toBeAllClose([1, 1, 1, 1, 1], 1e-12, 1e-12);

            const sh = df.SHIFT("x", 1);
            a.expect(sh[0]).toBeNaN();
            a.expect(sh.subarray(1)).toBeAllClose([1, 2, 4, 8], 1e-12, 1e-12);

            const df1 = df.DIFF("x", 1);
            a.expect(df1[0]).toBeNaN();
            a.expect(df1.subarray(1)).toBeAllClose([1, 2, 4, -4], 1e-12, 1e-12);

            const rsum = df.ROLLING_SUM("x", 2);
            a.expect(rsum[0]).toBeNaN();
            a.expect(rsum.subarray(1)).toBeAllClose([3, 6, 12, 12], 1e-12, 1e-12);
            const rmean = df.ROLLING_MEAN("x", 2);
            a.expect(rmean[0]).toBeNaN();
            a.expect(rmean.subarray(1)).toBeAllClose([1.5, 3, 6, 6], 1e-12, 1e-12);
            const rmin = df.ROLLING_MIN("x", 2);
            a.expect(rmin[0]).toBeNaN();
            a.expect(rmin.subarray(1)).toBeAllClose([1, 2, 4, 4], 1e-12, 1e-12);
            const rmax = df.ROLLING_MAX("x", 2);
            a.expect(rmax[0]).toBeNaN();
            a.expect(rmax.subarray(1)).toBeAllClose([2, 4, 8, 8], 1e-12, 1e-12);
            const rvar = df.ROLLING_VAR("x", 2);
            const rstd = df.ROLLING_STD("x", 2);
            a.expect(rvar[0]).toBeNaN();
            a.expect(rstd.subarray(1)).toBeAllClose(Float64Array.from(rvar.subarray(1), Math.sqrt), 1e-12, 1e-12);

            a.expect(df.EMA("x", 0.5)).toHaveLength(5);
            const pct = df.PCT_CHANGE("x", 1);
            a.expect(pct[0]).toBeNaN();
            a.expect(pct.subarray(1)).toBeAllClose([1, 1, 1, -0.5], 1e-12, 1e-12);

            const zs = df.ZSCORE("x");
            a.expect(zs).toHaveLength(5);
            a.expect(df.DELTA_SUM("x")).toBe(7);
            a.expect(df.DELTA_SUM_TIMESTAMP("x", "t")).toBe(7);

            df.ROLLING_SUM("x", 2, { out: "rs" });
            a.expect(df.TO_COLUMNS().rs[0]).toBeNaN();
            a.expect(df.TO_COLUMNS().rs.subarray(1)).toBeAllClose([3, 6, 12, 12], 1e-12, 1e-12);
        });
    });

    c.fn("pairwise_regression_and_ranges", (t) => {
        t.it("covers COV_*, CORR, REGR_*, RANK_CORR, CORR_MATRIX, COV_MATRIX, RATE, IRATE, BOUNDING_RATIO, EXPONENTIAL_TIME_DECAYED_*, RANGE_AGG, RANGE_INTERSECT_AGG", (a) => {
            const df = new DataFrame({
                x: new Float64Array([1, 2, 3, 4, 5]),
                y: new Float64Array([3, 5, 7, 9, 11]),
                t: new Float64Array([0, 10, 20, 30, 40]),
                lo: new Float64Array([1, 4, 2, 10, 12]),
                hi: new Float64Array([5, 8, 6, 15, 14]),
            });
            a.expect(df.COV_POP("x", "y")).toBeCloseTo(4, 12);
            a.expect(df.COV_SAMP("x", "y")).toBeCloseTo(5, 12);
            a.expect(df.CORR("x", "y")).toBeCloseTo(1, 12);
            a.expect(df.REGR_SLOPE("y", "x")).toBeCloseTo(2, 12);
            a.expect(df.REGR_INTERCEPT("y", "x")).toBeCloseTo(1, 12);
            a.expect(df.REGR_R2("y", "x")).toBeCloseTo(1, 12);
            a.expect(df.REGR_AVG_X("y", "x")).toBeCloseTo(3, 12);
            a.expect(df.REGR_AVG_Y("y", "x")).toBeCloseTo(7, 12);
            a.expect(df.REGR_COUNT("x", "y")).toBe(5);
            a.expect(df.REGR_SXX("y", "x")).toBeCloseTo(10, 12);
            a.expect(df.REGR_SYY("y", "x")).toBeCloseTo(40, 12);
            a.expect(df.REGR_SXY("y", "x")).toBeCloseTo(20, 12);
            a.expect(df.RANK_CORR("x", "y")).toBeCloseTo(1, 12);

            const cm = df.CORR_MATRIX(["x", "y"]);
            a.expect(cm.n).toBe(2);
            a.expect(cm.matrix).toBeAllClose([1, 1, 1, 1], 1e-12, 1e-12);

            const covm = df.COV_MATRIX(["x", "y"]);
            a.expect(covm.n).toBe(2);
            a.expect(covm.matrix).toBeAllClose([2.5, 5, 5, 10], 1e-12, 1e-12);

            a.expect(df.RATE("y", "t")).toBeCloseTo(0.2, 12);
            a.expect(df.IRATE("y", "t")).toBeCloseTo(0.2, 12);
            a.expect(df.BOUNDING_RATIO("x", "y")).toBeCloseTo(2, 12);

            a.expect(df.EXPONENTIAL_TIME_DECAYED_AVG("y", "t", 10)).toBeFinite();
            a.expect(df.EXPONENTIAL_TIME_DECAYED_SUM("y", "t", 10)).toBeFinite();
            a.expect(df.EXPONENTIAL_TIME_DECAYED_COUNT("y", "t", 10)).toBeGreaterThan(0);
            a.expect(df.EXPONENTIAL_TIME_DECAYED_MAX("y", "t", 10)).toBeFinite();

            const union = df.RANGE_AGG("lo", "hi");
            a.expect(union.starts).toBeAllClose([1, 10], 1e-12, 1e-12);
            a.expect(union.ends).toBeAllClose([8, 15], 1e-12, 1e-12);

            const ov = new DataFrame({
                lo: new Float64Array([1, 3, 2]),
                hi: new Float64Array([10, 8, 9]),
            });
            a.expect(ov.RANGE_INTERSECT_AGG("lo", "hi")).toEqual({ start: 3, end: 8 });
        });
    });

    c.fn("reshape", (t) => {
        t.it("covers JOIN, ASOF_JOIN, CONCAT, RESAMPLE, PIVOT, MELT", (a) => {
            const left = new DataFrame({
                k: new Int32Array([1, 2, 3]),
                lv: new Float64Array([10, 20, 30]),
            });
            const right = new DataFrame({
                k: new Int32Array([2, 3, 4]),
                rv: new Float64Array([200, 300, 400]),
            });
            a.expect(left.JOIN(right, "k", "k", "inner").ROWS).toBe(2);
            a.expect(left.JOIN(right, "k", "k", "left").ROWS).toBe(3);
            a.expect(left.JOIN(right, "k", "k", "right").ROWS).toBe(3);
            a.expect(left.JOIN(right, "k", "k", "outer").ROWS).toBe(4);

            const quotes = new DataFrame({
                t: new Int32Array([10, 20, 30]),
                bid: new Float64Array([100, 101, 102]),
            });
            const trades = new DataFrame({
                t: new Int32Array([15, 25, 35]),
                px: new Float64Array([100.5, 101.5, 102.5]),
            });
            const asof = trades.ASOF_JOIN(quotes, "t", "t");
            a.expect(asof.ROWS).toBe(3);
            a.expect(asof.TO_COLUMNS().bid).toBeAllClose([100, 101, 102], 1e-12, 1e-12);

            const cat = left.CONCAT(left);
            a.expect(cat.ROWS).toBe(6);

            const tsDf = new DataFrame({
                t: new Float64Array([0, 5, 10, 15, 20]),
                v: new Float64Array([1, 2, 3, 4, 5]),
            });
            const rs = tsDf.RESAMPLE("t", 10, "sum");
            a.expect(rs.ROWS).toBe(3);
            a.expect(rs.TO_COLUMNS().bucket).toBeAllClose([0, 10, 20], 1e-12, 1e-12);
            a.expect(rs.TO_COLUMNS().value).toBeAllClose([5, 25, 20], 1e-12, 1e-12);
            a.expect(tsDf.RESAMPLE("t", 10, "count").TO_COLUMNS().value).toBeAllClose([2, 2, 1], 1e-12, 1e-12);
            a.expect(tsDf.RESAMPLE("t", 10, "mean").TO_COLUMNS().value).toBeAllClose([2.5, 12.5, 20], 1e-12, 1e-12);
            a.expect(tsDf.RESAMPLE("t", 10, "min").TO_COLUMNS().value).toBeAllClose([0, 10, 20], 1e-12, 1e-12);
            a.expect(tsDf.RESAMPLE("t", 10, "max").TO_COLUMNS().value).toBeAllClose([5, 15, 20], 1e-12, 1e-12);

            const longDf = new DataFrame({
                id: ["r1", "r1", "r2", "r2"],
                col: ["a", "b", "a", "b"],
                val: new Float64Array([1, 2, 3, 4]),
            });
            const piv = longDf.PIVOT("id", "col", "val", "sum");
            a.expect(piv.ROWS).toBe(2);
            a.expect(piv.COLUMNS).toContain("a");
            a.expect(piv.COLUMNS).toContain("b");

            const melted = piv.MELT(["id"], ["a", "b"]);
            a.expect(melted.ROWS).toBe(4);
        });
    });
});

m.fn("prototypeIntegrity", (t) => {
    t.it("does not pollute built-in prototypes across DataFrame operations", (a) => {
        verify.prototypeIntegrity(a, () => {
            const df = makeBaseFrame();
            df.GROUP_BY_SUM("g", "x");
            df.TO_JSON();
            df.TO_CSV();
        });
    });
});

m.run();

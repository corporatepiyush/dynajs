// Every DataFrame verb that converts arguments with user JS is driven with that JS mutating the same frame:
// appending columns ({out}, which moves the column table), overwriting them, and transferring or shrinking their buffers.
import { suite } from "../lib/kit.js";
import { DataFrame } from "dyna:dataframe";

const t = suite("dataframe-mutate-midcall");
const N = 512;
const mkSrc = () => ({
    t: Float64Array.from({ length: N }, (_, i) => i),
    v: Float64Array.from({ length: N }, (_, i) => (i * 7) % 31 - 15),
    k: Int32Array.from({ length: N }, (_, i) => i % 5),
});
const mk = (src) => new DataFrame({ t: src.t, v: src.v, k: src.k, s: Array.from({ length: N }, (_, i) => "g" + (i % 4)) });
const show = (r) => JSON.stringify(r && typeof r.TO_COLUMNS === "function" ? r.TO_COLUMNS() : r, (_, x) => ArrayBuffer.isView(x) ? Array.from(x) : x);

let fired = 0;
const append = (df) => () => { for (let i = 0; i < 48; i++) df.ABS("v", { out: "z" + fired++ }); };
const detach = (df, src) => () => {
    append(df)();
    for (const a of [src.t, src.v, src.k]) a.buffer.transfer();
    let cols = {};
    try { cols = df.TO_COLUMNS(); } catch (e) { if (!(e instanceof TypeError)) throw e; }
    for (const c of Object.values(cols)) if (ArrayBuffer.isView(c)) c.buffer.transfer();
};
const str = (s, hit) => ({ toString() { hit(); return s; } });
const num = (n, hit) => ({ valueOf() { hit(); return n; } });
const arr = (items, hit) => {
    const a = items.slice();
    const last = a.length - 1, keep = a[last];
    Object.defineProperty(a, last, { enumerable: true, get() { hit(); return keep; } });
    return a;
};

const bag = (h) => new Proxy({ out: "t" }, { ownKeys(o) { h(); return Reflect.ownKeys(o); } });
const inPlace = (df, r) => df.SELECT(["t"]);

const cases = {
    "ADD out bag": (df, h) => inPlace(df, df.ADD("v", 1, bag(h))),
    "ADD bag as operand": (df, h) => { try { df.ADD("v", bag(h)); } catch (e) { if (!/in-place form/.test(e.message)) throw e; } return df.SELECT(["s"]); },
    "FILL_NA out bag": (df, h) => inPlace(df, df.FILL_NA("v", 0, bag(h))),
    "ZSCORE out bag": (df, h) => inPlace(df, df.ZSCORE("v", bag(h))),
    "EMA out bag": (df, h) => inPlace(df, df.EMA("v", 0.5, bag(h))),
    "ROLLING_MEAN out bag": (df, h) => inPlace(df, df.ROLLING_MEAN("v", 4, bag(h))),
    "PCT_CHANGE out bag": (df, h) => inPlace(df, df.PCT_CHANGE("v", bag(h))),
    "SELECT names": (df, h) => df.SELECT(arr(["v", "s"], h)),
    "SELECT name toString": (df, h) => df.SELECT(["v", str("s", h)]),
    "DROP_COLUMNS names": (df, h) => df.DROP_COLUMNS(arr(["t", "k"], h)).SELECT(["v", "s"]),
    "ISIN string values": (df, h) => df.ISIN("s", arr(["g1", "g2"], h)),
    "ISIN numeric values": (df, h) => df.ISIN("v", [1, num(2, h)]),
    "ISIN column name": (df, h) => df.ISIN(str("v", h), [1, 2]),
    "GROUP_CONCAT sep": (df, h) => df.GROUP_CONCAT("s", str("|", h)),
    "GROUP_CONCAT numeric": (df, h) => df.GROUP_CONCAT("v", str("|", h)),
    "GROUP_ARRAY key toString": (df, h) => df.GROUP_ARRAY(str("s", h), "v"),
    "JOIN how": (df, h) => df.JOIN(new DataFrame({ k: new Int32Array([0, 1, 2]), w: new Float64Array([10, 11, 12]) }), "k", "k", str("inner", h)).SELECT(["t", "v", "k", "s", "w"]),
    "JOIN right key toString": (df, h) => df.JOIN(new DataFrame({ k: new Int32Array([0, 1, 2]) }), "k", str("k", h)).SELECT(["t", "v", "k", "s"]),
    "QUANTILES qs": (df, h) => df.QUANTILES("v", arr([0.25, 0.5], h)),
    "QUANTILES_TDIGEST qs": (df, h) => df.QUANTILES_TDIGEST("v", [0.25, num(0.5, h)]),
    "PIVOT agg": (df, h) => df.PIVOT("k", "s", "v", str("sum", h)),
    "PIVOT values toString": (df, h) => df.PIVOT("k", "s", str("v", h), "max"),
    "MELT idVars": (df, h) => df.MELT(arr(["k"], h), ["v", "t"]),
    "MELT valueVars": (df, h) => df.MELT(["k"], arr(["v", "t"], h)),
    "CORR_MATRIX cols": (df, h) => df.CORR_MATRIX(arr(["t", "v"], h)),
    "COV_MATRIX col toString": (df, h) => df.COV_MATRIX(["t", str("v", h)]),
    "RESAMPLE interval": (df, h) => df.RESAMPLE("t", num(16, h), "sum"),
    "RESAMPLE agg": (df, h) => df.RESAMPLE("t", 16, str("max", h)),
};

for (const [name, run] of Object.entries(cases)) {
    t.test(name + ": columns appended mid-call", (a) => {
        const want = show(run(mk(mkSrc()), () => {}));
        const src = mkSrc(), df = mk(src);
        let hits = 0;
        const h = () => { hits++; append(df)(); };
        a.eq(show(run(df, h)), want);
        a.ok(hits > 0, "the hostile conversion ran");
    });
    t.test(name + ": source buffers transferred mid-call", (a) => {
        const want = show(run(mk(mkSrc()), () => {}));
        const src = mkSrc(), df = mk(src);
        let hits = 0, once = false;
        const h = () => { hits++; if (!once) { once = true; detach(df, src)(); for (let i = 0; i < 64; i++) new Float64Array(N).fill(1e300); } };
        let got, err = null;
        try { got = show(run(df, h)); } catch (e) { err = e; }
        a.ok(hits > 0, "the hostile conversion ran");
        if (err) a.ok(err instanceof TypeError || err instanceof RangeError, err.constructor.name + ": " + err.message);
        else a.eq(got, want);
    });
}

const refusedOrDone = (fn) => { try { fn(); return true; } catch (e) { if (!(e instanceof TypeError || e instanceof RangeError)) throw e; return false; } };
const overwrite = (df) => { for (const c of ["t", "v", "k", "s"]) refusedOrDone(() => df.ABS("v", { out: c })); };
const resizable = () => {
    const src = mkSrc();
    for (const [key, a] of Object.entries(src)) {
        const ab = new ArrayBuffer(a.byteLength, { maxByteLength: a.byteLength * 2 });
        const view = new a.constructor(ab, 0, a.length);
        view.set(a);
        src[key] = view;
    }
    return src;
};

t.test("an {out} overwrite keeps type, length and buffer, and a non-Float64 target is refused", (a) => {
    const src = mkSrc(), df = mk(src);
    a.eq(refusedOrDone(() => df.ABS("v", { out: "k" })), false);
    a.eq(refusedOrDone(() => df.ABS("v", { out: "s" })), false);
    a.eq(refusedOrDone(() => df.ABS("v", { out: "t" })), true);
    a.eq(src.t.byteLength, N * 8);
    a.eq(src.t[1], df.ABS("v")[1]);
});

for (const [name, run] of Object.entries(cases)) {
    for (const [label, source, mutate] of [
        ["existing columns overwritten mid-call", mkSrc, (df) => overwrite(df)],
        ["resizable source buffers shrunk mid-call", resizable, (df, src) => { for (const x of [src.t, src.v, src.k]) refusedOrDone(() => x.buffer.resize(8)); }],
    ]) {
        t.test(name + ": " + label, (a) => {
            const src = source(), df = mk(src);
            let hits = 0, once = false;
            const h = () => { hits++; if (!once) { once = true; mutate(df, src); } };
            let err = null;
            try { show(run(df, h)); } catch (e) { err = e; }
            a.ok(hits > 0, "the hostile conversion ran");
            if (err) a.ok(err instanceof TypeError || err instanceof RangeError, err.constructor.name + ": " + err.message);
        });
    }
}

const boom = (items) => {
    const a = items.slice();
    Object.defineProperty(a, a.length - 1, { enumerable: true, get() { throw new SyntaxError("names boom"); } });
    return a;
};
for (const [name, run] of Object.entries({
    "SELECT": (df) => df.SELECT(boom(["v", "s"])),
    "DROP_COLUMNS": (df) => df.DROP_COLUMNS(boom(["t", "k"])),
    "MELT idVars": (df) => df.MELT(boom(["k"]), ["v"]),
    "MELT valueVars": (df) => df.MELT(["k"], boom(["v", "t"])),
    "FROM_RECORDS": (df) => df.FROM_RECORDS(boom([{ a: 1 }, { a: 2 }])),
})) {
    t.test(name + ": a throwing element getter propagates its own error", (a) => {
        a.throws(() => run(mk(mkSrc())), /names boom/);
    });
}

await t.run();

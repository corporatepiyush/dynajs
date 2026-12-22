// covers: contract dyna:csv.index -- parse, stringify, index, parseDataFrame and CSVFile reads against saved tables
import "./data_csv.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as C from "dyna:csv";
import * as F from "dyna:file";

const t = suite("csv-vectors-parametric-index");
const D = load("csv/csv");
const tables = D.tables.filter((_, i) => i % sanScale(1, 4) === 0);
const opts = (v, extra) => ({ delimiter: v.d, quote: v.q, ...extra });
const tmp = F.makeTempDir("dyna-param-csv-");
t.after(() => { try { F.removeAll(tmp); } catch (e) {} });

t.test("index over a string, bytes and a mapped file agrees cell by cell", (a) => {
    const te = new TextEncoder();
    for (const [i, v] of tables.entries()) {
        const sources = [v.text, te.encode(v.text)];
        if (i % 25 === 0) { const p = tmp.join("t" + i + ".csv"); F.writeFile(p, v.text); sources.push(p); }
        for (const src of sources) {
            const ix = C.index(src, opts(v));
            a.deep(ix.headers, v.rows[0], "headers #" + i);
            a.eq(ix.rowCount, v.rows.length - 1, "rowCount #" + i);
            a.eq(ix.columnCount, v.rows[0].length);
            for (let row = 0; row < ix.rowCount; row++) a.deep(ix.row(row), v.rows[row + 1], "row " + row + " #" + i);
            for (let col = 0; col < Math.min(ix.columnCount, 6); col++) {
                const want = v.rows.slice(1).map((x) => x[col]);
                a.deep(ix.column(col), want, "column " + col + " #" + i);
                for (let row = 0; row < ix.rowCount; row += 3) a.eq(ix.get(row, col), want[row]);
                const dict = ix.column(col, "dict");
                a.deep(Array.from(dict.codes, (c) => dict.values[c]), want, "dict #" + i);
                a.deep(dict.values, [...new Set(want)], "dict order #" + i);
            }
        }
    }
});

t.test("typed columns: f64, i32 and i64 parse the decimal text exactly", (a) => {
    const nums = [];
    for (let k = -300; k <= 300; k++) nums.push(k * 7919 % 2147483647, k);
    nums.push(2147483647, -2147483648, 0, 1, -1);
    const text = "n\n" + nums.join("\n") + "\n";
    const ix = C.index(text);
    a.deep(Array.from(ix.column("n", "i32")), nums);
    a.deep(Array.from(ix.column("n", "f64")), nums);
    a.deep(Array.from(ix.column(0, "i64")), nums.map(BigInt));
    const floats = ["0.5", "-0.25", "1e3", "1E-3", "+4", "123456789.125", "-0", "9007199254740993", "1.7976931348623157e308", "5e-324", ""];
    const fx = C.index("x,y\n" + floats.map((s) => s + ",1").join("\n") + "\n");
    a.deep(Array.from(fx.column("x", "f64")), floats.map((s) => (s === "" ? NaN : Number(s))));
    const big = ["9223372036854775807", "-9223372036854775808", "0"];
    a.deep(Array.from(C.index("b\n" + big.join("\n")).column("b", "i64")), big.map(BigInt));
});

await t.run();

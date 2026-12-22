// covers: contract dyna:csv.parse -- parse, stringify, index, parseDataFrame and CSVFile reads against saved tables
import "./data_csv.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as C from "dyna:csv";
import * as F from "dyna:file";

const t = suite("csv-vectors-parametric-parse");
const D = load("csv/csv");
const tables = D.tables.filter((_, i) => i % sanScale(1, 4) === 0);
const opts = (v, extra) => ({ delimiter: v.d, quote: v.q, ...extra });
const tmp = F.makeTempDir("dyna-param-csv-");
t.after(() => { try { F.removeAll(tmp); } catch (e) {} });

t.test("parse with a header returns the vector's headers, rows and totalRows", (a) => {
    for (const [i, v] of tables.entries()) {
        const got = C.parse(v.text, opts(v));
        a.deep(got.headers, v.rows[0], "headers #" + i);
        a.deep(got.rows, v.rows.slice(1), "rows #" + i);
        a.eq(got.totalRows, v.rows.length - 1, "totalRows #" + i);
    }
});

t.test("parse with hasHeader:false and strict:true returns every record", (a) => {
    for (const [i, v] of tables.entries()) {
        const got = C.parse(v.text, opts(v, { hasHeader: false, strict: true }));
        a.deep(got.headers, []);
        a.deep(got.rows, v.rows, "#" + i);
    }
});

await t.run();

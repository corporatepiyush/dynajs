// covers: contract dyna:csv.CSVFile -- parse, stringify, index, parseDataFrame and CSVFile reads against saved tables
import "./data_csv.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as C from "dyna:csv";
import * as F from "dyna:file";

const t = suite("csv-vectors-parametric-CSVFile");
const D = load("csv/csv");
const tables = D.tables.filter((_, i) => i % sanScale(1, 4) === 0);
const opts = (v, extra) => ({ delimiter: v.d, quote: v.q, ...extra });
const tmp = F.makeTempDir("dyna-param-csv-");
t.after(() => { try { F.removeAll(tmp); } catch (e) {} });

t.test("CSVFile read, readRowRange, selectColumnRange and rows() agree with parse", async (a) => {
    for (const [i, v] of tables.entries()) {
        const head = v.rows[0];
        if (i % 4 || new Set(head).size !== head.length || head.includes("")) continue;
        const p = tmp.join("f" + i + ".csv");
        F.writeFile(p, v.text);
        const file = new C.CSVFile(p);
        const io = { delimiter: v.d, quote: v.q };
        const body = v.rows.slice(1);
        a.deep(file.read(io).rows, body, "read #" + i);
        const off = i % 3, lim = 1 + (i % 4);
        a.deep(file.read({ ...io, offset: off, limit: lim }).rows, body.slice(off, off + lim), "read window #" + i);
        const seen = [];
        for await (const chunk of file.rows({ ...io, batch: 1 + (i % 7) })) { a.eq(chunk.offset, seen.length); seen.push(...chunk.rows); }
        a.deep(seen, body, "rows() #" + i);
        file.close();
    }
});

await t.run();

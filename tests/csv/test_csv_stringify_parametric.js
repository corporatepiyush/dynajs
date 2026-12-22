// covers: contract dyna:csv.stringify -- parse, stringify, index, parseDataFrame and CSVFile reads against saved tables
import "./data_csv.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as C from "dyna:csv";
import * as F from "dyna:file";

const t = suite("csv-vectors-parametric-stringify");
const D = load("csv/csv");
const tables = D.tables.filter((_, i) => i % sanScale(1, 4) === 0);
const opts = (v, extra) => ({ delimiter: v.d, quote: v.q, ...extra });
const tmp = F.makeTempDir("dyna-param-csv-");
t.after(() => { try { F.removeAll(tmp); } catch (e) {} });

t.test("stringify then parse gives back the table, header derived from record rows", (a) => {
    for (const [i, v] of tables.entries()) {
        if (v.rows[0][0].startsWith("\uFEFF")) continue;
        const text = C.stringify(v.rows, opts(v));
        a.ok(text.endsWith("\n"), "ends in LF #" + i);
        a.deep(C.parse(text, opts(v, { hasHeader: false, strict: true })).rows, v.rows, "positional #" + i);
        const head = v.rows[0];
        if (new Set(head).size !== head.length || head.some((h) => /^(0|[1-9]\d*)$/.test(h) || h === "__proto__") || v.rows.length < 2) continue;
        const records = v.rows.slice(1).map((row) => Object.fromEntries(head.map((h, k) => [h, row[k]])));
        const back = C.parse(C.stringify(records, opts(v)), opts(v));
        a.deep(back.headers, head, "record header #" + i);
        a.deep(back.rows, v.rows.slice(1), "record rows #" + i);
        if (!v.rows[1][0].startsWith("\uFEFF")) a.deep(C.parse(C.stringify(records, opts(v, { hasHeader: false })), opts(v, { hasHeader: false })).rows, v.rows.slice(1), "no header #" + i);
    }
});

t.test("a first field that starts with U+FEFF survives stringify then parse", (a) => {
    for (const rows of [[["\uFEFF"]], [["\uFEFFa", "b"]], [["\uFEFF\uFEFF", ""]]]) {
        a.deep(C.parse(C.stringify(rows), { hasHeader: false }).rows, rows);
    }
});

await t.run();

// covers: contract dyna:csv.CSVFile -- window caps
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { CSVFile } from "dyna:csv";
import * as F from "dyna:file";

const t = suite("csv-file-window-caps-worst-case");
const DIR = F.makeTempDir("dyna-param-csvw-");
const open = (name) => new CSVFile(new F.Path(DIR + "/" + name));
const fill = (f, n) => f.create({ headers: ["a", "b"], rows: Array.from({ length: n }, (_, i) => [i, i]), overwrite: true });

t.after(() => F.removeAll(DIR));

t.test("window caps: 100 rows for row ranges, 1000 for column values, raised by maxRows; never both forms", (a) => {
    const f = open("w.csv");
    fill(f, 1500);
    a.eq(f.readRowRange({ start: 0, end: 100 }).rows.length, 100);
    a.throws(() => f.readRowRange({ start: 0, end: 101 }), undefined, "101 rows");
    a.eq(f.readRowRange({ start: 0, end: 101, maxRows: 101 }).rows.length, 101);
    a.throws(() => f.selectColumnRange({ columns: ["a"], start: 0, end: 101 }), undefined, "101 selected");
    a.eq(f.readColumnValuesRange({ column: "a", start: 0, end: 1000 }).length, 1000);
    a.throws(() => f.readColumnValuesRange({ column: "a", start: 0, end: 1001 }), undefined, "1001 values");
    for (const m of ["readRowRange", "readColumnValuesRange", "selectColumnRange"]) a.throws(() => f[m]({ column: "a", columns: ["a"], start: 0, end: 1, offset: 0, limit: 1 }), undefined, "both forms " + m);
});

await t.run();

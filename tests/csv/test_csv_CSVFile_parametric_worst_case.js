// covers: contract dyna:csv.CSVFile -- malformed text, hostile options and rows, limits of dyna:csv
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, hostileProxy, returnsOrThrowsError, sharedView } from "../lib/worstcase.js";
import * as C from "dyna:csv";
import * as F from "dyna:file";

const t = suite("csv-worst-case-CSVFile");
const tmp = F.makeTempDir("dyna-param-csv-wc-");
t.after(() => { try { F.removeAll(tmp); } catch (e) {} });

t.test("CSVFile: missing file, bad row and column indexes, use after close leave the file intact", (a) => {
    const path = tmp.join("x.csv");
    const f = new C.CSVFile(path);
    a.throws(() => f.read(), undefined, "read before create");
    f.create({ headers: ["a", "b"], rows: [["1", "2"]] });
    a.throws(() => f.create({ headers: ["z"] }), undefined, "no overwrite");
    a.throws(() => f.create({ headers: ["a", 1], overwrite: true }), TypeError);
    const before = F.readFile(path, "utf8");
    for (const bad of [() => f.removeRow({ row: 1 }), () => f.removeRow({ row: -1 }), () => f.updateCell({ row: 5, column: "a", value: "v" }),
        () => f.updateCell({ row: 0, column: "zz", value: "v" }), () => f.updateCell({ row: 0, columnIndex: 2, value: "v" }),
        () => f.removeColumn({ column: "zz" }), () => f.renameColumn({ oldName: "zz", newName: "y" }),
        () => f.readRowRange({ start: 0, offset: 0 }), () => f.readColumnValuesRange({ column: "zz" }), () => f.addRow({ rows: [["1"]], bogus: 1 })]) {
        a.throws(bad, undefined, String(bad));
        a.eq(F.readFile(path, "utf8"), before, "file changed by a refused call: " + String(bad));
    }
    f.close(); f.close();
    a.eq(f.closed, true);
    for (const m of ["read", "addRow", "removeRow", "addColumn", "updateCell"]) a.throws(() => f[m]({ row: 0 }), TypeError, m + " after close");
});

await t.run();

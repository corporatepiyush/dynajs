// covers: contract dyna:csv.CSVFile -- refused mutation
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { throwingCoercer } from "../lib/worstcase.js";
import { CSVFile } from "dyna:csv";
import * as F from "dyna:file";

const t = suite("csv-file-refused-mutation-worst-case");
const DIR = F.makeTempDir("dyna-param-csvw-");
const open = (name) => new CSVFile(new F.Path(DIR + "/" + name));
const fill = (f, n) => f.create({ headers: ["a", "b"], rows: Array.from({ length: n }, (_, i) => [i, i]), overwrite: true });

t.after(() => F.removeAll(DIR));

t.test("a refused mutation leaves the file byte-identical", (a) => {
    const f = open("m.csv");
    fill(f, 3);
    const before = F.readFile(DIR + "/m.csv", "utf8");
    for (const [n, op] of [["create over existing", () => f.create({ headers: ["x"] })], ["row -1", () => f.updateCell({ row: -1, column: "a", value: "v" })],
        ["row 3", () => f.updateCell({ row: 3, column: "a", value: "v" })], ["no column", () => f.updateCell({ row: 0, column: "z", value: "v" })],
        ["column 2", () => f.updateCell({ row: 0, columnIndex: 2, value: "v" })], ["remove row 3", () => f.removeRow({ row: 3 })], ["remove column z", () => f.removeColumn({ column: "z" })],
        ["rename z", () => f.renameColumn({ oldName: "z", newName: "y" })], ["addRow null", () => f.addRow(null)], ["addRow rows 1", () => f.addRow({ rows: 1 })],
        ["hook", () => f.addRow({ rows: [["1", throwingCoercer(new Error("m"))]] })]]) {
        a.throws(op, undefined, n);
        a.eq(F.readFile(DIR + "/m.csv", "utf8"), before, "written by " + n);
    }
    for (const headers of [[1], ["a", , "c"], [null], "ab"]) a.throws(() => open("h.csv").create({ headers }), TypeError, JSON.stringify(headers));
});

await t.run();

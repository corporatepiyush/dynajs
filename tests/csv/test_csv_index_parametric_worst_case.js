// covers: contract dyna:csv.index -- malformed text, hostile options and rows, limits of dyna:csv
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, hostileProxy, returnsOrThrowsError, sharedView } from "../lib/worstcase.js";
import * as C from "dyna:csv";
import * as F from "dyna:file";

const t = suite("csv-worst-case-index");
const tmp = F.makeTempDir("dyna-param-csv-wc-");
t.after(() => { try { F.removeAll(tmp); } catch (e) {} });

t.test("index: every out-of-range row and column is refused", (a) => {
    const ix = C.index("a,b\n1,2\n3,4\n");
    for (const row of [-1, 2, 3, 2 ** 31, 2 ** 32, 2 ** 53]) {
        a.throws(() => ix.get(row, 0), RangeError, "get row " + row);
        a.throws(() => ix.row(row), RangeError, "row " + row);
    }
    for (const col of ["c", "", "A", "a\0", 2, -1, 2 ** 32]) {
        a.throws(() => ix.get(0, col), undefined, "get column " + String(col));
        a.throws(() => ix.column(col), undefined, "column " + String(col));
    }
    for (const dt of ["", "F64", "f32", "string"]) a.throws(() => ix.column("a", dt), undefined, "dtype " + dt);
});

t.test("a cell that does not fit the dtype is a TypeError naming it", (a) => {
    for (const [dt, cells] of [["f64", ["x", "1x", "0x10", "Infinity", "NaN", " 1", "1 ", "--1", "1.2.3"]],
        ["i32", ["2147483648", "-2147483649", "1.5", "x", "", "99999999999999999999"]], ["i64", ["9223372036854775808", "-9223372036854775809", "1.5", "x"]]]) {
        for (const c of cells) a.throws(() => C.index('n,pad\n"' + c + '",0\n').column("n", dt), TypeError, dt + " " + JSON.stringify(c));
    }
});

await t.run();

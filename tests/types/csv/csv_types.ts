// tests/types/csv: compile-time contract of src/modules/csv/csv.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { parse, index, CsvTable, DictColumn } from "dyna:csv";

type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const t: CsvTable = parse("a,b\n1,2\n", { delimiter: ",", hasHeader: true });
t.rows[0][0].toUpperCase();
const ix = index("a,b\n1,2\n");
const d = ix.column("a", "dict");
assert<Eq<typeof d, DictColumn>>();
const f = ix.column(0, "f64");
assert<Eq<typeof f, Float64Array>>();
// @ts-expect-error unknown dtype
ix.column(0, "u8");
// @ts-expect-error hasHeader is boolean
parse("x", { hasHeader: "yes" });
import { stringify as csvStr, CSVFile } from "dyna:csv";
csvStr([[1, "a", true, null, undefined, 2n]]);
csvStr([{ a: 1, b: "x", c: true, d: null, e: undefined, f: 3n }], { hasHeader: false });
// @ts-expect-error rows are an array (TypeError)
csvStr("x");
// @ts-expect-error a Symbol cannot be converted to text (TypeError)
csvStr([{ a: Symbol("s") }]);
declare const cf: CSVFile;
cf.addRow({ rows: [{ a: 1, b: true, c: null }] });
cf.addRow({ rows: [[1, "x", false, null]] });
cf.addRow([5, "y", undefined]);
// @ts-expect-error a Symbol cannot be converted to text (TypeError)
cf.addRow({ rows: [{ a: Symbol("s") }] });
index(new Int16Array(2));
index(new SharedArrayBuffer(4));
// @ts-expect-error a DataView is TypeError
index(new DataView(new ArrayBuffer(4)));
// @ts-expect-error a number is TypeError
index(5);
// @ts-expect-error an Array is TypeError
index([1]);

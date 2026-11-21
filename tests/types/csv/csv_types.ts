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

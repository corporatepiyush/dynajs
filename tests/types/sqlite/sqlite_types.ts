// tests/types/sqlite: compile-time contract of src/modules/sqlite/sqlite.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_runtime_probe.js.
import { SQLite } from "dyna:sqlite";
import type { SQLiteAsync, SQLiteRow, SQLiteValue } from "dyna:sqlite";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const db = new SQLite(":memory:", { bigint: true });
const rows = db.query("select 1 as a, 'x' as b, x'01' as c, null as d", []);
assert<Eq<typeof rows, SQLiteRow[]>>();
const one = db.queryOne("select 1 as a", []);
assert<Eq<typeof one, SQLiteRow | null>>();
const tx = db.transaction(() => 42);
assert<Eq<typeof tx, number>>();
const a: SQLiteAsync = db.async;
const qAsync = a.query("select 1 as a", []);
assert<Eq<typeof qAsync, Promise<SQLiteRow[]>>>();
const qOneAsync = a.queryOne("select 1 as a", []);
assert<Eq<typeof qOneAsync, Promise<SQLiteRow | null>>>();
const eAsync = a.exec("create table t(x int)");
assert<Eq<typeof eAsync, Promise<number>>>();
const mAsync = a.execMany("insert into t values(?)", [[1], [2]]);
assert<Eq<typeof mAsync, Promise<number>>>();
const cAsync = a.close();
assert<Eq<typeof cAsync, Promise<void>>>();
const ad = db[Symbol.asyncDispose]();
assert<Eq<typeof ad, Promise<void>>>();
const v: SQLiteValue | undefined = rows[0]?.["a"];
if (typeof v === "number" || typeof v === "bigint") v.toString();
else if (typeof v === "string") v.toUpperCase();
else if (v instanceof Uint8Array) v.byteLength;
// @ts-expect-error a column value is never a boolean or an object
const bad: SQLiteValue = true;
void bad;

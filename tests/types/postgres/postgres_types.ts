// tests/types/postgres: compile-time contract of src/modules/postgres/postgres.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_runtime_probe.js.
import { PostgreSQL } from "dyna:postgres";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const pg = new PostgreSQL({ host: "h" });
pg.copyFrom("COPY t FROM STDIN", "a\tb\n");
pg.copyFrom("COPY t FROM STDIN", new Uint8Array(4), { highWaterMark: 1024 });
pg.copyFrom("COPY t FROM STDIN", new Int16Array(2));
pg.copyFrom("COPY t FROM STDIN", new SharedArrayBuffer(4));
pg.copyFrom("COPY t FROM STDIN", ["a\n", new Uint8Array(1), new ArrayBuffer(1)]);
async function* gen() { yield "a"; yield new Uint8Array(1); }
pg.copyFrom("COPY t FROM STDIN", gen());
// @ts-expect-error a DataView is TypeError
pg.copyFrom("COPY t FROM STDIN", new DataView(new ArrayBuffer(4)));
// @ts-expect-error a number is TypeError
pg.copyFrom("COPY t FROM STDIN", 5);
const it = pg.queryIter("select 1");
assert<Eq<typeof it, AsyncIterableIterator<Record<string, unknown>>>>();

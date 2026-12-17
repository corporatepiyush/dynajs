// tests/types/serialize: compile-time contract of src/modules/serialize/serialize.d.ts decode results and structuredClone transfer (tsc --strict --noEmit); each @ts-expect-error is a runtime throw (runtime behaviour re-probed when authored; see REPORT types2).
import { BSONEncode, BSONDecode, ObjectId, Timestamp, Decimal128, Binary, BSONRegExp, MinKey, MaxKey, Code, structuredClone } from "dyna:serialize";
import type { BSONValue } from "dyna:serialize";

type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const doc = BSONDecode(BSONEncode({ a: 1 }));
assert<Eq<typeof doc, { [key: string]: BSONValue }>>();
const v: BSONValue = doc["a"];
if (typeof v === "number") { const n: number = v; void n; }
else if (v instanceof Date) { const ms: number = v.getTime(); void ms; }
else if (typeof v === "bigint") { const b: bigint = v; void b; }
else if (Array.isArray(v)) { const first: BSONValue = v[0]; void first; }
else if (v instanceof ObjectId || v instanceof Timestamp || v instanceof Decimal128 || v instanceof Binary || v instanceof BSONRegExp || v instanceof MinKey || v instanceof MaxKey || v instanceof Code) void v;
assert<Eq<typeof v, BSONValue>>();
BSONDecode(new Uint8Array(5));
BSONDecode(new ArrayBuffer(5));
BSONEncode({ a: new Date(0), b: 5n, c: /x/g, d: [1, "x", null] });

const ab = new ArrayBuffer(8);
structuredClone({ ab }, { transfer: [ab] });
structuredClone(1, { transfer: new Set([ab]) });
structuredClone(1, { transfer: [new ReadableStream()] });
// @ts-expect-error a view is DataCloneError
structuredClone(1, { transfer: [new Uint8Array(1)] });
// @ts-expect-error a plain object is DataCloneError
structuredClone(1, { transfer: [{}] });
// @ts-expect-error a string is TypeError
structuredClone(1, { transfer: ["x"] });

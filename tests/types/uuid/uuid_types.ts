// tests/types/uuid: compile-time contract of src/modules/uuid/uuid.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_runtime_probe.js.
import * as uuid from "dyna:uuid";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const s: string = uuid.v4();
const b: Uint8Array = uuid.v4({ as: "bytes" });
const sb: Uint8Array = uuid.v7({ as: "bytes" });
const s2: string = uuid.v4({ as: "string" });
// @ts-expect-error as is "string" or "bytes"
uuid.v4({ as: "hex" });
// @ts-expect-error unknown option keys are TypeError
uuid.v4({ x: 1 });
uuid.v8({ fill: new Uint8Array(16) });
uuid.v8({ fill: new ArrayBuffer(16) });
uuid.v8({ fill: new DataView(new ArrayBuffer(16)) });
// @ts-expect-error fill is required (TypeError)
uuid.v8({});
// @ts-expect-error fill is bytes, never a string (TypeError)
uuid.v8({ fill: "x" });
const c: -1 | 0 | 1 = uuid.compare(uuid.NIL, uuid.MAX);
// @ts-expect-error two UUID strings are required (TypeError)
uuid.compare(1, 2);
uuid.v5(uuid.NAMESPACE_DNS, "name");
uuid.v5(uuid.NAMESPACE_DNS, new Uint8Array(2));
uuid.v5(new Uint8Array(16), "name");
uuid.v3(uuid.NAMESPACE_URL, "name");
// @ts-expect-error a name is text or bytes (TypeError)
uuid.v5(uuid.NAMESPACE_DNS, 5);
const raw: Uint8Array = uuid.bytes(uuid.NIL);
uuid.fromBytes(raw);
// @ts-expect-error fromBytes takes bytes (TypeError)
uuid.fromBytes("x");
assert<Eq<ReturnType<typeof uuid.validate>, boolean>>();
uuid.validate(5);
uuid.ULID(undefined, { monotonic: true });
uuid.ULID(1700000000000n);
// @ts-expect-error unknown option keys are TypeError
uuid.ULID(undefined, { z: 1 });
uuid.NanoID(10);
uuid.NanoIDAlphabet("ab", 8);
void s; void b; void sb; void s2; void c;

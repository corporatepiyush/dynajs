// covers: contract dyna:uuid.*
// Each check pairs with a line of tests/types/uuid/uuid_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_uuid_probe");
import * as uuid from "dyna:uuid";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
ok(typeof uuid.v4() === "string" && uuid.v4({ as: "bytes" }) instanceof Uint8Array && uuid.v4({ as: "bytes" }).length === 16 && uuid.v7({ as: "bytes" }).length === 16, "uuid as string|bytes");
await throws("uuid v4 as hex", () => uuid.v4({ as: "hex" }), TypeError);
await throws("uuid v4 unknown key", () => uuid.v4({ x: 1 }), TypeError);
await throws("uuid v8 no fill", () => uuid.v8({}), TypeError);
await throws("uuid v8 string fill", () => uuid.v8({ fill: "x" }), TypeError);
for (const [l, f] of [["u8", new Uint8Array(16)], ["ArrayBuffer", new ArrayBuffer(16)], ["DataView", new DataView(new ArrayBuffer(16))]]) ok(typeof uuid.v8({ fill: f }) === "string", "uuid v8 fill " + l);
await throws("uuid compare numbers", () => uuid.compare(1, 2), TypeError);
ok(uuid.compare(uuid.NIL, uuid.MAX) === -1, "uuid compare result");
await throws("uuid v5 numeric name", () => uuid.v5(uuid.NAMESPACE_DNS, 5), TypeError);
ok(uuid.v5(uuid.NAMESPACE_DNS, new Uint8Array(2)).length === 36 && uuid.v5(uuid.bytes(uuid.NAMESPACE_DNS), "a") === uuid.v5(uuid.NAMESPACE_DNS, "a"), "uuid v5 bytes name and bytes namespace");
await throws("uuid fromBytes string", () => uuid.fromBytes("x"), TypeError);
await throws("uuid ulid unknown opt", () => uuid.ulid(undefined, { z: 1 }), TypeError);
ok(uuid.ulid(1700000000000n).length === 26 && uuid.ulid(undefined, { monotonic: true }).length === 26, "uuid ulid bigint and monotonic");
ok(uuid.validate(5) === false, "uuid validate accepts any value");
// semver
print("test_types_uuid_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();

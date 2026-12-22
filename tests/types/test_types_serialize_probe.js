// covers: contract dyna:serialize.*
// Each check pairs with a line of tests/types/serialize/serialize_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_serialize_probe");
import * as ser from "dyna:serialize";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
const kinds = (r) => r.map((x) => x === null ? "null" : x && x.constructor ? x.constructor.name : typeof x).join();
await throws("transfer view", () => ser.structuredClone({}, { transfer: [new Uint8Array(1)] }), Error);
await throws("transfer plain obj", () => ser.structuredClone({}, { transfer: [{}] }), Error);
await throws("transfer string", () => ser.structuredClone({}, { transfer: ["x"] }), TypeError);
{ const ab = new ArrayBuffer(4); ser.structuredClone({ ab }, { transfer: [ab] }); ok(ab.byteLength === 0, "AB transfer detaches"); }
{ const v = ser.bsonDecode(ser.bsonEncode({ n: 1, big: 5n, d: new Date(0), o: new ser.ObjectId(), arr: [1, "x"] })); ok(typeof v.n === "number" && typeof v.big === "bigint" && v.d instanceof Date && v.o instanceof ser.ObjectId && Array.isArray(v.arr), "bsonDecode value kinds"); }
await throws("bsonEncode array", () => ser.bsonEncode([1]), TypeError);
await throws("bsonEncode null", () => ser.bsonEncode(null), TypeError);
// webrtc
print("test_types_serialize_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();

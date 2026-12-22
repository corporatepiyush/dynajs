// covers: contract dyna:posix.*
// Each check pairs with a line of tests/types/posix/posix_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_posix_probe");
import * as px from "dyna:posix";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
await throws("posix.read string buffer", () => px.read(0, "x"), TypeError);

// ---- slice 3 ----
const te = new TextEncoder();
const kinds = (r) => r.map((x) => x === null ? "null" : x && x.constructor ? x.constructor.name : typeof x).join();
const sab4 = () => { const s = new SharedArrayBuffer(4); new Uint8Array(s).set([0x30, 0x03, 0x02, 0x01]); return s; };
// uuid
print("test_types_posix_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();

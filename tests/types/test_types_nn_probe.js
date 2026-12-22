// covers: contract dyna:nn.*
// Each check pairs with a line of tests/types/nn/nn_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_nn_probe");
import * as nn from "dyna:nn";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
for (const n of ["Tensor", "SafeTensors", "BertEncoder", "CrossEncoder"]) { const p = nn[n].prototype; ok(["close", "dispose", "closed"].every((k) => k in p) && Symbol.dispose in p, "nn." + n + " has the four DynResource members"); }
print("test_types_nn_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();

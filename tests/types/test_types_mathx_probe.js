// covers: contract dyna:mathx.*
// Each check pairs with a line of tests/types/mathx/mathx_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_mathx_probe");
import * as mx from "dyna:mathx";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
{
    const A = (...a) => new mx.NDArray(...a);
    ok(JSON.stringify([A([1, 2, 3]).toArray(), A([[1, 2], [3, 4]]).toArray(), A(5).toArray()]) === "[[1,2,3],[[1,2],[3,4]],5]", "mathx toArray number nesting");
    ok(JSON.stringify([A(new Uint8Array([1, 0]), [2], { dtype: "bool" }).toArray(), A(new Uint8Array([1]), [], { dtype: "bool" }).toArray()]) === "[[true,false],true]", "mathx toArray bool and 0-d bool");
    ok(JSON.stringify(A(new Float64Array(0), [0]).toArray()) === "[]", "mathx toArray empty");
}
// args
print("test_types_mathx_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();

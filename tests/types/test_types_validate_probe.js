// covers: contract dyna:validate.*
// Each check pairs with a line of tests/types/validate/validate_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_validate_probe");
import * as vd from "dyna:validate";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
await throws("validate isEmail number", () => vd.isEmail(5), TypeError);
await throws("validate isURL null", () => vd.isURL(null), TypeError);
await throws("validate isJWT unknown option", () => vd.isJWT("a", { x: 1 }), TypeError);
await throws("validate isStrongPassword string minLength", () => vd.isStrongPassword("x", { minLength: "8" }), TypeError);
await throws("validate isStrongPassword unknown option", () => vd.isStrongPassword("x", { z: 1 }), TypeError);
ok(vd.isStrongPassword("Aa1!aaaa", { minLength: 8, minLower: 1, minUpper: 1, minDigits: 1, minSymbols: 1 }) === true, "validate isStrongPassword options");
// url
print("test_types_validate_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();

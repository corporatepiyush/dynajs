// covers: contract dyna:unicode.*
// Each check pairs with a line of tests/types/unicode/unicode_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_unicode_probe");
import * as uni from "dyna:unicode";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
await throws("unicode width number", () => uni.width(5), TypeError);
await throws("unicode width ambiguous 3", () => uni.width("a", { ambiguous: 3 }), RangeError);
await throws("unicode charWidth string", () => uni.charWidth("a"), RangeError);
await throws("unicode graphemes bytes", () => uni.graphemes(new Uint8Array(1)), TypeError);
await throws("unicode slice start text", () => uni.slice("abc", "x"), RangeError);
await throws("unicode truncate position", () => uni.truncate("abc", 2, { position: "left" }), RangeError);
await throws("unicode truncate without columns", () => uni.truncate("abc"), TypeError);
await throws("unicode pad align", () => uni.pad("a", 3, { align: "middle" }), RangeError);
await throws("unicode wrap bytes", () => uni.wrap(new Uint8Array(1), 3), TypeError);
ok(uni.width(new Uint8Array([97, 98])) === 2 && uni.width(new SharedArrayBuffer(2)) === 0 && uni.charWidth(0x41, { ambiguous: 2 }) === 1, "unicode byte views and options");
print("test_types_unicode_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();

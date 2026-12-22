// covers: contract dyna:url.*
// Each check pairs with a line of tests/types/url/url_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_url_probe");
import * as url from "dyna:url";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
await throws("url formEncode string", () => url.formEncode("x"), TypeError);
await throws("url formEncode null", () => url.formEncode(null), TypeError);
await throws("url formEncode symbol", () => url.formEncode({ a: Symbol("s") }), TypeError);
ok(url.formEncode({ a: 1, b: "x y", c: true, d: null, e: undefined, f: 2n }) === "a=1&b=x+y&c=true&d=null&f=2", "url formEncode scalars (undefined skipped)");
ok(JSON.stringify(url.formDecode("a=1&a=2&b=%20")) === '{"a":"2","b":" "}', "url formDecode last wins");
// schema
print("test_types_url_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();

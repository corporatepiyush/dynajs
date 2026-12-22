// covers: contract dyna:dataframe.*
// Each check pairs with a line of tests/types/dataframe/dataframe_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_dataframe_probe");
import * as dfm from "dyna:dataframe";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
{
    const f = new dfm.DataFrame({ a: new Float64Array([1]) });
    ok(JSON.stringify(f.FROM_RECORDS([{ a: 1, b: "x" }, { a: 2, b: "y" }]).TO_RECORDS()) === '[{"a":1,"b":"x"},{"a":2,"b":"y"}]', "dataframe FROM_RECORDS numeric+string columns");
    ok(JSON.stringify(f.FROM_RECORDS([{ a: 1, b: true, c: null, d: undefined, e: 2n }]).TO_RECORDS()) === '[{"a":1,"b":"true","c":"null","d":null,"e":"2"}]', "dataframe FROM_RECORDS scalar coercion");
    ok(JSON.stringify(f.FROM_RECORDS([{ a: 1 }, { a: undefined }, { a: NaN }]).TO_RECORDS()) === '[{"a":1},{"a":null},{"a":null}]', "dataframe numeric column keeps undefined/NaN as null");
    ok(JSON.stringify(f.FROM_RECORDS([{ a: 1 }, { a: "x" }]).TO_RECORDS()) === '[{"a":"1"},{"a":"x"}]', "dataframe mixed column is string");
    await throws("dataframe FROM_RECORDS object", () => f.FROM_RECORDS({ a: 1 }), TypeError);
    await throws("dataframe FROM_RECORDS array row", () => f.FROM_RECORDS([[1, 2]]), TypeError);
    await throws("dataframe FROM_RECORDS zero rows", () => f.FROM_RECORDS([]), RangeError);
}
// html Sanitizer allow
print("test_types_dataframe_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();

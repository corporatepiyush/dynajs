// covers: contract dyna:xml.*
// Each check pairs with a line of tests/types/xml/xml_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_xml_probe");
import * as xml from "dyna:xml";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
{
    const x = (s) => xml.xmlToObject(xml.xmlParse(s));
    ok(JSON.stringify(x("<r a='1'><b>t</b><b>u</b><c><d>1</d></c>text</r>")) === '{"r":{"@a":"1","b":["t","u"],"c":{"d":"1"},"#text":"text"}}', "xml xmlToObject attrs/repeat/#text");
    ok(JSON.stringify(x("<r/>")) === '{"r":{}}' && JSON.stringify(x("<r>hello</r>")) === '{"r":"hello"}' && JSON.stringify(x("<r a='1' b='2'/>")) === '{"r":{"@a":"1","@b":"2"}}', "xml xmlToObject empty/text/attrs-only");
    ok(JSON.stringify(x("<r a='1'>x<b/><b>y</b></r>")) === '{"r":{"@a":"1","b":[{},"y"],"#text":"x"}}', "xml xmlToObject mixed array of object|string");
    await throws("xml xmlToObject string", () => xml.xmlToObject("x"), TypeError);
    await throws("xml xmlToObject plain object", () => xml.xmlToObject({}), TypeError);
}
// log
print("test_types_xml_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();

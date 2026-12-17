// tests/types/xml: compile-time contract of src/modules/xml/xml.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_runtime_probe.js.
import { XMLParse, XMLToObject } from "dyna:xml";
import type { XMLElement, XMLObject } from "dyna:xml";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const el = XMLParse("<r a='1'><b>t</b></r>") as XMLElement;
const o: XMLObject = XMLToObject(el);
assert<Eq<ReturnType<typeof XMLToObject>, XMLObject>>();
const r = o["r"];
if (typeof r === "object" && !Array.isArray(r)) { const a = r["@a"]; if (typeof a === "string") a.toUpperCase(); }
// @ts-expect-error an XMLObject value is text, an object or an array of them
const bad: XMLObject = { r: 5 };
// @ts-expect-error XMLToObject takes an element (TypeError)
XMLToObject("x");
void bad;

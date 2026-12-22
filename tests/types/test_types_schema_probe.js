// covers: contract dyna:schema.*
// Each check pairs with a line of tests/types/schema/schema_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_schema_probe");
import * as sch from "dyna:schema";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
for (const [l, v] of [["number", 5], ["null", null], ["undefined", undefined], ["array", []]]) await throws("schema compile " + l, () => sch.Schema.compile(v), TypeError);
await throws("schema compile bad JSON text", () => sch.Schema.compile("x"), SyntaxError);
ok(sch.Schema.compile(true).validate(1).valid && !sch.Schema.compile(false).validate(1).valid && !sch.Schema.compile('{"type":"number"}').validate("x").valid && sch.Schema.compile({ type: "string" }).validate("x").valid, "schema compile object|boolean|JSON text");
for (const [l, v] of [["string", "x"], ["null", null], ["array", []]]) await throws("schema resources " + l, () => sch.Schema.compile({}, { resources: v }), TypeError);
await throws("schema resource number", () => sch.Schema.compile({ $ref: "http://x/a" }, { resources: { "http://x/a": 5 } }), TypeError);
await throws("schema resource JSON text", () => sch.Schema.compile({ $ref: "http://x/a" }, { resources: { "http://x/a": '{"type":"number"}' } }), TypeError);
ok(sch.Schema.compile({ $ref: "http://x/a" }, { resources: { "http://x/a": { type: "number" } } }).validate(1).valid && sch.Schema.compile({ $ref: "http://x/a" }, { resources: { "http://x/a": true } }).validate(1).valid, "schema resources object|boolean");
await throws("schema formats strict", () => sch.Schema.compile({}, { formats: "strict" }), Error);
ok(sch.Schema.validate(sch.Schema.compile({ type: "number" }), 1).valid && sch.Schema.validate({ type: "number" }, 1).valid, "schema validate compiled|source");
ok(sch.Schema.compile(sch.Schema.compile({ type: "number" })).validate(1).valid, "schema compile accepts a compiled schema");
ok(sch.Schema.validate(true, 1).valid && !sch.Schema.validate(false, 1).valid && sch.Schema.validate('{"type":"number"}', 1).valid && !sch.Schema.validate('{"type":"number"}', "x").valid, "schema validate boolean|JSON text");
for (const [l, v] of [["number", 5], ["null", null], ["undefined", undefined], ["array", []]]) await throws("schema validate " + l, () => sch.Schema.validate(v, 1), TypeError);
await throws("schema validate bad JSON text", () => sch.Schema.validate("x", 1), SyntaxError);
// scrape
print("test_types_schema_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();

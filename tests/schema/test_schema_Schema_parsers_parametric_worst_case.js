// covers: contract dyna:schema.Schema -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase } from "../lib/grammar.js";
import { Schema } from "dyna:schema";

const t = suite("schema-parsers-worst-case-Schema");

// input grammars
const schemaNode = (r, d = 0) => (d > 3 || r.bool(4) ? r.pick([true, false, {}, { type: r.pick(["string", "number", "integer", "object", "array", "boolean", "null", "nope", 1]) }]) : Object.fromEntries(r.times(1 + r.int(3), () => r.pick([
    () => ["properties", { a: schemaNode(r, d + 1), __proto__x: schemaNode(r, d + 1) }], () => ["items", schemaNode(r, d + 1)], () => ["prefixItems", [schemaNode(r, d + 1)]], () => ["allOf", [schemaNode(r, d + 1)]], () => ["anyOf", r.bool() ? [] : [schemaNode(r, d + 1)]], () => ["oneOf", [schemaNode(r, d + 1)]], () => ["not", schemaNode(r, d + 1)],
    () => ["if", schemaNode(r, d + 1)], () => ["then", schemaNode(r, d + 1)], () => ["$ref", r.pick(["#", "#/$defs/x", "#/nope", "#a", "urn:x", "http://x/y#z", "%", ""])], () => ["$defs", { x: schemaNode(r, d + 1) }], () => ["$id", r.pick(["urn:x", "http://x/y", "#a", "a b", "/rel"])], () => ["$anchor", r.pick(["a", "1", ""])],
    () => ["$dynamicRef", r.pick(["#a", "#"])], () => ["$dynamicAnchor", "a"], () => ["pattern", r.pick(["a+", "(", "^(a+)+$", "\\p{L}", "[", ""])], () => [r.pick(["minimum", "maximum", "multipleOf", "exclusiveMinimum"]), r.pick([0, -1, 1e308, 0.1, "1"])], () => [r.pick(["minLength", "maxItems", "minContains", "maxProperties"]), r.pick([0, 1, -1, 1.5, 2 ** 53])],
    () => ["required", r.pick([["a"], ["a", "a"], [1], "a"])], () => ["enum", r.pick([[], [1, "1", null], 1])], () => ["const", r.pick([null, 0, [1], {}])], () => ["format", r.pick(["email", "date-time", "uri", "ipv6", "uuid", "regex", "nope"])], () => ["unevaluatedProperties", schemaNode(r, d + 1)], () => ["dependentRequired", { a: ["b"] }], () => ["contains", schemaNode(r, d + 1)]])())));

parserCase(t, "schema.Schema.compile", "text", sanScale(30000, 3000), 1000, (r) => JSON.stringify(schemaNode(r)), (v) => Schema.compile(v).validate({ a: [1, "x", null] }));

await t.run();

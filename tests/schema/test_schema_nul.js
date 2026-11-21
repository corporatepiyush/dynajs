// covers: dyna:schema.Schema
// A property name holding a NUL byte is a different name from the part before it; a keyword or option string with one is refused.
// Mutants: names copied as C strings; the NUL check in dyn_sc_str_kw removed.
import { Schema } from "dyna:schema";
import { suite } from "../lib/kit.js";

const t = suite("schema-nul");
const valid = (s, v, opts) => Schema.compile(s, opts).validate(v).valid;

t.test("NUL in property names", (a) => {
    a.eq(valid({ required: ["a\0b"] }, { a: 1 }), false, "required: prefix only");
    a.eq(valid({ required: ["a\0b"] }, { "a\0b": 1 }), true, "required: full name");
    a.eq(valid({ properties: { "a\0b": { type: "string" } } }, { a: 1 }), true, "properties: prefix untouched");
    a.eq(valid({ properties: { "a\0b": { type: "string" } } }, { "a\0b": 1 }), false, "properties: full name checked");
    a.eq(valid({ properties: { a: { type: "string" } } }, { "a\0z": 1 }), true, "instance name with NUL");
    a.eq(valid({ dependentRequired: { "k\0": ["v\0w"] } }, { k: 1 }), true, "dependentRequired: other trigger");
    a.eq(valid({ dependentRequired: { "k\0": ["v\0w"] } }, { "k\0": 1, v: 1 }), false, "dependentRequired: need");
    a.eq(valid({ dependentRequired: { "k\0": ["v\0w"] } }, { "k\0": 1, "v\0w": 1 }), true, "dependentRequired: met");
    a.eq(valid({ dependentSchemas: { "k\0": false } }, { k: 1 }), true, "dependentSchemas: other");
    a.eq(valid({ dependentSchemas: { "k\0": false } }, { "k\0": 1 }), false, "dependentSchemas: trigger");
    a.eq(valid({ patternProperties: { "^a\0b$": false } }, { a: 1 }), true, "pattern: prefix");
    a.eq(valid({ patternProperties: { "^a\0b$": false } }, { "a\0b": 1 }), false, "pattern: full");
});

t.test("NUL in keyword and option strings", (a) => {
    a.throws(() => Schema.compile({}, { formats: "annotation\0x" }), TypeError, "formats");
    a.throws(() => Schema.compile({}, { baseUri: "http://a\0b" }), TypeError, "baseUri");
});

t.test("NUL in names seen through $ref and error messages", (a) => {
    for (const kw of ["$defs", "definitions", "properties", "dependentSchemas"]) {
        const s = { [kw]: { "a\0b": { type: "string" } }, $ref: "#/" + kw + "/a%00b" };
        a.eq(valid(s, "x"), true, kw + ": ref by full name resolves");
        a.eq(valid(s, 1), false, kw + ": ref by full name applies");
        a.throws(() => Schema.compile({ [kw]: { "a\0b": false }, $ref: "#/" + kw + "/a" }), TypeError, kw + ": the prefix is another name");
    }
    const msg = (s, v) => Schema.compile(s).validate(v).errors[0].message;
    a.eq(msg({ required: ["a\0b"] }, {}), "must have required property 'a\\u0000b'", "required message");
    a.eq(msg({ dependentRequired: { "k\0": ["v\0w"] } }, { "k\0": 1 }), "must have property 'v\\u0000w' when 'k\\u0000' is present", "dependentRequired message");
});

await t.run();

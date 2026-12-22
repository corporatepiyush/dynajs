// covers: contract dyna:schema.Schema -- bad sources, accessors, cycles, deep input, catastrophic patterns and formats
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError } from "../lib/worstcase.js";
import { Schema } from "dyna:schema";

const t = suite("schema-worst-case-Schema");

t.test("a source that is not an object, boolean or JSON text is refused", (a) => {
    for (const s of [undefined, null, 1, 1n, [], Symbol("s")]) a.throws(() => Schema.compile(s), TypeError, typeof s);
    for (const s of ["", "{", "{a:1}", "tru", "{}}"]) a.throws(() => Schema.compile(s), SyntaxError, JSON.stringify(s));
});

for (const [name, schema, instance] of [["property", { properties: { a: { type: "string" } } }, () => ({ get a() { throw new Error("ran"); } })],
    ["required", { required: ["a"], properties: { a: true } , type: "object"}, () => Object.defineProperty({}, "a", { get() { throw new Error("ran"); }, enumerable: true })],
    ["item", { items: { type: "number" } }, () => Object.defineProperty([1, 2], 0, { get() { throw new Error("ran"); }, enumerable: true })]]) {
    t.test("an accessor the schema reads is never run and makes the result invalid: " + name, (a) => {
        const r = Schema.validate(schema, instance());
        a.eq(r.valid, false);
        a.ok(r.errors.some((e) => e.keyword === "accessor"), JSON.stringify(r.errors));
    });
}

t.test("prototype-named properties are own data only", (a) => {
    const s = Schema.compile({ required: ["toString"] });
    a.eq(s.validate({}).valid, false);
    a.eq(s.validate({ toString: 1 }).valid, true);
    a.eq(Schema.validate({ required: ["__proto__"] }, {}).valid, false);
    a.eq(Schema.validate({ required: ["__proto__"] }, JSON.parse('{"__proto__":1}')).valid, true);
    a.eq(({}).polluted, undefined);
});

t.test("cyclic and very deep instances and schemas terminate", (a) => {
    const cyc = {};
    cyc.c = cyc;
    const rec = { $defs: { n: { properties: { c: { $ref: "#/$defs/n" } } } }, $ref: "#/$defs/n" };
    returnsOrThrowsError(a, () => Schema.validate(rec, cyc), "cyclic instance");
    returnsOrThrowsError(a, () => Schema.compile({ $ref: "#" }).validate(1), "self ref");
    for (const n of [100, sanScale(100000, 10000)]) {
        let inst = {}, sch = {};
        for (let i = 0; i < n; i++) { inst = { c: inst }; sch = { not: sch }; }
        returnsOrThrowsError(a, () => Schema.validate(rec, inst), "deep instance " + n);
        returnsOrThrowsError(a, () => Schema.compile(sch), "deep schema " + n);
    }
    const self = { allOf: [] };
    self.allOf.push(self);
    returnsOrThrowsError(a, () => Schema.compile(self), "cyclic schema object");
});

t.test("a catastrophic pattern is cut off with RangeError", (a) => {
    const s = Schema.compile({ pattern: "^(a+)+$" });
    a.throws(() => s.validate("a".repeat(60) + "!"), RangeError);
    a.throws(() => Schema.validate({ patternProperties: { "^(a|a)*$": true } }, { ["a".repeat(60) + "!"]: 1 }), RangeError);
});

t.test("registered formats: asserted, duplicate refused, a throwing validator surfaces", (a) => {
    Schema.registerFormat("even-len", (v) => v.length % 2 === 0);
    Schema.registerFormat("boom", () => { throw new RangeError("boom"); });
    a.eq(Schema.validate({ format: "even-len" }, "ab").valid, true);
    a.eq(Schema.validate({ format: "even-len" }, "a").valid, false);
    a.eq(Schema.validate({ format: "even-len" }, 3).valid, true, "strings only");
    a.eq(Schema.compile({ format: "even-len" }, { formats: "annotation" }).validate("a").valid, true);
    a.throws(() => Schema.registerFormat("even-len", () => true));
    returnsOrThrowsError(a, () => Schema.validate({ format: "boom" }, "x"), "throwing format");
});

t.test("random keyword values never crash compile or validate", (a) => {
    const KEYS = ["type", "enum", "required", "properties", "items", "$ref", "$id", "$anchor", "pattern", "minimum", "allOf", "not", "if", "$defs", "unevaluatedItems", "$dynamicRef"];
    const VALS = [null, -1, 0, 1e400, "", "#", "#/nope", "http://x/y", "[", "string", [], [1], {}, { type: 1 }, true, false, ["a", "a"]];
    // the case holds indexes, so the key and value tables above stay the only source of the values
    const list = inputs("schema/keyword_soup", sanScale(6000, 1000), (rng) => [Array.from({ length: 1 + rng.int(3) }, () => [rng.u32(), rng.u32()]), rng.u32()]);
    for (const [pairs, instance] of list) {
        const s = {};
        for (const [k, v] of pairs) s[KEYS[k % KEYS.length]] = VALS[v % VALS.length];
        returnsOrThrowsError(a, () => Schema.compile(s).validate(VALS[instance % VALS.length]), JSON.stringify(s));
    }
});

await t.run();

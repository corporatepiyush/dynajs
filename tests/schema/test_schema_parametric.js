// covers: contract dyna:schema.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { Schema } from "dyna:schema";

const t = suite("schema-parametric");
const tr = createTracker("schema");

t.test("Schema.compile, Schema.validate: Draft 2020-12 core keywords & boolean/JSON schemas", (a) => {
    a.eq(Schema.validate(true, { anything: 1 }).valid, true);
    a.eq(Schema.validate(false, 123).valid, false);
    a.eq(Schema.validate('{"type":"integer","minimum":0}', 5).valid, true);
    a.eq(Schema.validate('{"type":"integer","minimum":0}', -1).valid, false);
    a.throws(() => Schema.compile("{bad json"), SyntaxError);
    a.throws(() => Schema.compile([]), TypeError);
    a.throws(() => Schema.compile(42), TypeError);
    tr.hitN("edge", 7, "Schema.sources");

    const userSchema = Schema.compile({
        type: "object",
        required: ["id", "name", "tags"],
        additionalProperties: false,
        properties: {
            id: { type: "integer", minimum: 1, maximum: 10000 },
            name: { type: "string", minLength: 2, maxLength: 32, pattern: "^[A-Za-z0-9_]+$" },
            score: { type: "number", exclusiveMinimum: 0, exclusiveMaximum: 100, multipleOf: 0.5 },
            role: { enum: ["admin", "user", "guest"] },
            ver: { const: 2 },
            tags: { type: "array", items: { type: "string" }, minItems: 1, maxItems: 5, uniqueItems: true },
            tuple: { prefixItems: [{ type: "string" }, { type: "integer" }], items: false },
        },
        dependentRequired: { role: ["ver"] },
    });

    const ok = userSchema.validate({
        id: 10, name: "Alice_1", score: 50.5, role: "admin", ver: 2,
        tags: ["a", "b"], tuple: ["k", 7],
    });
    a.eq(ok.valid, true);
    a.deep(ok.errors, []);

    const bads = [
        { id: 0, name: "Alice", tags: ["a"] },
        { id: 1, name: "A", tags: ["a"] },
        { id: 1, name: "Bad Name!", tags: ["a"] },
        { id: 1, name: "Alice", tags: ["a", "a"] },
        { id: 1, name: "Alice", tags: [] },
        { id: 1, name: "Alice", tags: ["a"], extra: 1 },
        { id: 1, name: "Alice", tags: ["a"], role: "admin" },
        { id: 1, name: "Alice", tags: ["a"], score: 0 },
        { id: 1, name: "Alice", tags: ["a"], score: 10.3 },
        { id: 1, name: "Alice", tags: ["a"], tuple: ["k", 1, "extra"] },
    ];
    for (const inst of bads) {
        const res = userSchema.validate(inst);
        a.eq(res.valid, false);
        a.ok(res.errors.length >= 1);
        a.eq(typeof res.errors[0].path, "string");
        a.eq(typeof res.errors[0].keyword, "string");
        a.eq(typeof res.errors[0].message, "string");
        tr.hit("edge", "Schema.keywords");
    }

    const accObj = {};
    Object.defineProperty(accObj, "id", { get() { return 1; }, enumerable: true });
    const accRes = Schema.validate({ type: "object", properties: { id: { type: "integer" } } }, accObj);
    a.eq(accRes.valid, false);
    a.ok(accRes.errors.some((e) => e.keyword === "accessor"));
    tr.hit("edge", "Schema.accessor");
});

t.test("combinators (allOf/anyOf/oneOf/not/if-then-else), $ref/$defs/resources, formats & registerFormat", (a) => {
    const cond = Schema.compile({
        if: { properties: { kind: { const: "num" } }, required: ["kind"] },
        then: { properties: { val: { type: "number" } }, required: ["val"] },
        else: { properties: { val: { type: "string" } }, required: ["val"] },
    });
    a.eq(cond.validate({ kind: "num", val: 5 }).valid, true);
    a.eq(cond.validate({ kind: "num", val: "x" }).valid, false);
    a.eq(cond.validate({ kind: "str", val: "x" }).valid, true);
    a.eq(cond.validate({ kind: "str", val: 5 }).valid, false);

    const comb = Schema.compile({
        allOf: [{ type: "integer" }],
        oneOf: [{ multipleOf: 3 }, { multipleOf: 5 }],
        not: { const: 9 },
    });
    a.eq(comb.validate(3).valid, true);
    a.eq(comb.validate(5).valid, true);
    a.eq(comb.validate(15).valid, false);
    a.eq(comb.validate(9).valid, false);
    a.eq(comb.validate(7).valid, false);

    const withRef = Schema.compile(
        {
            $id: "https://example.test/root.json",
            type: "object",
            properties: {
                item: { $ref: "https://example.test/defs.json#/$defs/posInt" },
                local: { $ref: "#myAnchor" },
            },
            $defs: {
                tag: { $anchor: "myAnchor", type: "string", minLength: 1 },
            },
        },
        {
            resources: {
                "https://example.test/defs.json": {
                    $defs: { posInt: { type: "integer", minimum: 1 } },
                },
            },
        },
    );
    a.eq(withRef.validate({ item: 5, local: "ok" }).valid, true);
    a.eq(withRef.validate({ item: 0, local: "ok" }).valid, false);
    a.eq(withRef.validate({ item: 5, local: "" }).valid, false);

    const fmtAnnot = Schema.compile({ type: "string", format: "email" }, { formats: "annotation" });
    a.eq(fmtAnnot.validate("not-an-email").valid, true);
    const fmtAssert = Schema.compile({ type: "string", format: "email" }, { formats: "assertion" });
    a.eq(fmtAssert.validate("a@b.co").valid, true);
    a.eq(fmtAssert.validate("not-an-email").valid, false);

    const fmtName = "param_even_len_" + Date.now();
    Schema.registerFormat(fmtName, (s) => s.length % 2 === 0);
    a.throws(() => Schema.registerFormat(fmtName, () => true), Error);
    const customFmt = Schema.compile({ type: "string", format: fmtName });
    a.eq(customFmt.validate("ab").valid, true);
    a.eq(customFmt.validate("abc").valid, false);
    tr.hitN("edge", 16, "Schema.advanced");

    const rng = makeRng(1901);
    const numSchema = Schema.compile({
        type: "object",
        properties: {
            x: { type: "integer", minimum: -50, maximum: 50 },
            y: { type: "string", minLength: 1, maxLength: 10 },
            zs: { type: "array", items: { type: "boolean" }, maxItems: 4 },
        },
        required: ["x", "y"],
    });
    const iters = sanScale(480, 180);
    for (let i = 0; i < iters; i++) {
        const x = rng.range(-80, 80);
        const y = rng.ascii(rng.range(0, 14));
        const zs = Array.from({ length: rng.range(0, 6) }, () => rng.bool());
        const want = x >= -50 && x <= 50 && y.length >= 1 && y.length <= 10 && zs.length <= 4;
        const r = numSchema.validate({ x, y, zs });
        a.eq(r.valid, want);
        tr.hit("random", "Schema.validate");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

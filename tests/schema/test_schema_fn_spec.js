// covers: contract dyna:schema.* -- function-level spec for JSON Schema compilation, validation, and formats
import { describeModule, verify } from "dyna:test";
import { Schema } from "dyna:schema";

const m = describeModule("dyna:schema");

m.cls("Schema", (c) => {
    c.fn("compile", (t) => {
        t.it("compiles plain objects, JSON text, boolean schemas, and already-compiled schemas", (a) => {
            const sTrue = Schema.compile(true);
            a.expect(sTrue.validate(123).valid).toBe(true);
            a.expect(sTrue.validate({ a: 1 }).valid).toBe(true);

            const sFalse = Schema.compile(false);
            const rFalse = sFalse.validate("anything");
            a.expect(rFalse.valid).toBe(false);
            a.expect(rFalse.errors.length).toBeGreaterThan(0);

            const sJson = Schema.compile("{\"type\":\"integer\",\"minimum\":10}");
            a.expect(sJson.validate(10).valid).toBe(true);
            a.expect(sJson.validate(9).valid).toBe(false);

            const sObj = Schema.compile({ type: "string", minLength: 2 });
            a.expect(sObj.validate("ab").valid).toBe(true);
            a.expect(sObj.validate("a").valid).toBe(false);
            const sRecompiled = Schema.compile(sObj);
            a.expect(sRecompiled.validate("ab").valid).toBe(true);
            a.expect(sRecompiled.validate("a").valid).toBe(false);
            a.expect(Schema.validate(sObj, "ab").valid).toBe(true);
            a.expect(Schema.validate(sObj, "a").valid).toBe(false);
        });

        t.it("resolves $defs, $ref, $id, $anchor, $dynamicRef, and external resources", (a) => {
            const linked = Schema.compile({
                $id: "https://example.test/schemas/node",
                $defs: {
                    node: {
                        type: "object",
                        properties: {
                            value: { type: "integer" },
                            next: { $ref: "#/$defs/node" },
                        },
                        required: ["value"],
                        additionalProperties: false,
                    },
                },
                $ref: "#/$defs/node",
            });
            a.expect(linked.validate({ value: 1, next: { value: 2 } }).valid).toBe(true);
            const badLinked = linked.validate({ value: 1, next: { value: "two" } });
            a.expect(badLinked.valid).toBe(false);
            a.expect(badLinked.errors[0].path).toBe("/next/value");
            a.expect(badLinked.errors[0].keyword).toBe("type");

            const withAnchor = Schema.compile({
                $id: "https://example.test/anchored",
                $defs: {
                    posInt: { $anchor: "pos", type: "integer", minimum: 1 },
                },
                $ref: "#pos",
            });
            a.expect(withAnchor.validate(5).valid).toBe(true);
            a.expect(withAnchor.validate(0).valid).toBe(false);

            const withRes = Schema.compile(
                { $ref: "https://example.test/common/tag.json" },
                {
                    baseUri: "https://example.test/root.json",
                    resources: {
                        "https://example.test/common/tag.json": {
                            type: "string",
                            pattern: "^[a-z]+$",
                        },
                    },
                }
            );
            a.expect(withRes.validate("alpha").valid).toBe(true);
            a.expect(withRes.validate("123").valid).toBe(false);

            const withDyn = Schema.compile(
                {
                    $id: "https://example.test/ext-list",
                    $defs: {
                        item: { $dynamicAnchor: "item", type: "string" },
                    },
                    $ref: "https://example.test/base-list",
                },
                {
                    resources: {
                        "https://example.test/base-list": {
                            $id: "https://example.test/base-list",
                            type: "array",
                            items: { $dynamicRef: "#item" },
                            $defs: {
                                defaultItem: { $dynamicAnchor: "item", type: "integer" },
                            },
                        },
                    },
                }
            );
            a.expect(withDyn.validate(["a", "b"]).valid).toBe(true);
            a.expect(withDyn.validate([1, 2]).valid).toBe(false);
        });

        t.it("honors formats option modes: registered, annotation, and assertion", (a) => {
            const sAnno = Schema.compile({ type: "string", format: "email" }, { formats: "annotation" });
            a.expect(sAnno.validate("not-an-email").valid).toBe(true);

            const sAssert = Schema.compile({ type: "string", format: "email" }, { formats: "assertion" });
            a.expect(sAssert.validate("alice@example.com").valid).toBe(true);
            const badEmail = sAssert.validate("not-an-email");
            a.expect(badEmail.valid).toBe(false);
            a.expect(badEmail.errors[0].keyword).toBe("format");

            const sIp = Schema.compile({ type: "string", format: "ipv4" }, { formats: "assertion" });
            a.expect(sIp.validate("192.0.2.1").valid).toBe(true);
            a.expect(sIp.validate("999.0.2.1").valid).toBe(false);

            const sUuid = Schema.compile({ type: "string", format: "uuid" }, { formats: "assertion" });
            a.expect(sUuid.validate("550e8400-e29b-41d4-a716-446655440000").valid).toBe(true);
            a.expect(sUuid.validate("not-a-uuid").valid).toBe(false);
        });

        t.it("rejects non-schema inputs, malformed JSON, unknown opts keys, and hostile args", (a) => {
            a.throws(() => Schema.compile(null), TypeError);
            a.throws(() => Schema.compile(123), TypeError);
            a.throws(() => Schema.compile([]), TypeError);
            a.throws(() => Schema.compile("{bad json"), SyntaxError);
            a.throws(() => Schema.compile({}, { bogusOpt: 1 }), TypeError);
            a.throws(() => Schema.compile({}, { formats: "invalid-mode" }));

            verify.hostileArgs(a, (x) => Schema.compile(x));
            verify.hostileArgs(a, (x) => Schema.compile({}, x));
            verify.prototypeIntegrity(a, () => {
                Schema.compile({ type: "number" });
            });
        });
    });

    c.fn("validate", (t) => {
        t.it("validates types, const, enum, numeric, and string constraints", (a) => {
            const s = Schema.compile({
                type: "object",
                properties: {
                    kind: { const: "order" },
                    status: { enum: ["open", "closed"] },
                    nullable: { type: ["string", "null"] },
                    qty: { type: "integer", minimum: 1, maximum: 100, multipleOf: 5 },
                    price: { type: "number", exclusiveMinimum: 0, exclusiveMaximum: 1000 },
                    code: { type: "string", minLength: 3, maxLength: 6, pattern: "^[A-Z]+$" },
                    active: { type: "boolean" },
                },
                required: ["kind", "status", "qty", "price", "code"],
                additionalProperties: false,
            });

            const ok = {
                kind: "order",
                status: "open",
                nullable: null,
                qty: 15,
                price: 99.95,
                code: "ABC",
                active: true,
            };
            a.expect(s.validate(ok)).toEqual({ valid: true, errors: [] });

            const bad = {
                kind: "wrong",
                status: "pending",
                qty: 7,
                price: 0,
                code: "ab",
                extra: 1,
            };
            const res = s.validate(bad);
            a.expect(res.valid).toBe(false);
            const keywords = res.errors.map((e) => e.keyword);
            a.expect(keywords).toContain("const");
            a.expect(keywords).toContain("enum");
            a.expect(keywords).toContain("multipleOf");
            a.expect(keywords).toContain("exclusiveMinimum");
            a.expect(keywords).toContain("minLength");
            a.expect(keywords).toContain("pattern");
            a.expect(keywords).toContain("additionalProperties");
            for (const err of res.errors) {
                a.expect(typeof err.path).toBe("string");
                a.expect(typeof err.message).toBe("string");
                a.expect(typeof err.keyword).toBe("string");
            }
        });

        t.it("validates array keywords: prefixItems, items, minItems, maxItems, uniqueItems, contains", (a) => {
            const s = Schema.compile({
                type: "array",
                prefixItems: [{ type: "string" }, { type: "integer" }],
                items: { type: "boolean" },
                minItems: 2,
                maxItems: 4,
                uniqueItems: true,
                contains: { type: "integer", minimum: 10 },
                minContains: 1,
                maxContains: 1,
            });

            a.expect(s.validate(["ok", 12, true]).valid).toBe(true);
            a.expect(s.validate(["ok", 12, true, false]).valid).toBe(true);
            a.expect(s.validate(["ok"]).valid).toBe(false);
            a.expect(s.validate(["ok", 12, true, true]).valid).toBe(false);
            a.expect(s.validate(["ok", 5, true]).valid).toBe(false);
            a.expect(s.validate(["ok", 12, "not-bool"]).valid).toBe(false);
            a.expect(s.validate(["ok", 12, true, false, true]).valid).toBe(false);
        });

        t.it("validates object keywords: patternProperties, propertyNames, dependentRequired, dependentSchemas", (a) => {
            const s = Schema.compile({
                type: "object",
                minProperties: 1,
                maxProperties: 5,
                propertyNames: { pattern: "^[a-z_]+$" },
                patternProperties: {
                    "^num_": { type: "number" },
                },
                dependentRequired: {
                    credit_card: ["billing_address"],
                },
                dependentSchemas: {
                    vip: {
                        properties: { discount: { type: "number", maximum: 50 } },
                        required: ["discount"],
                    },
                },
            });

            a.expect(s.validate({ num_a: 1, credit_card: "4111", billing_address: "1 Main" }).valid).toBe(true);
            a.expect(s.validate({ vip: true, discount: 20 }).valid).toBe(true);
            a.expect(s.validate({}).valid).toBe(false);
            a.expect(s.validate({ BadName: 1 }).valid).toBe(false);
            a.expect(s.validate({ num_a: "str" }).valid).toBe(false);
            a.expect(s.validate({ credit_card: "4111" }).valid).toBe(false);
            a.expect(s.validate({ vip: true }).valid).toBe(false);
        });

        t.it("validates applicators: allOf, anyOf, oneOf, not, if/then/else, and unevaluatedProperties", (a) => {
            const s = Schema.compile({
                allOf: [
                    { type: "object", properties: { a: { type: "integer" } }, required: ["a"] },
                    {
                        anyOf: [
                            { properties: { b: { type: "string" } }, required: ["b"] },
                            { properties: { c: { type: "boolean" } }, required: ["c"] },
                        ],
                    },
                ],
                oneOf: [
                    { properties: { a: { minimum: 10 } } },
                    { properties: { a: { maximum: 5 } } },
                ],
                not: { properties: { a: { const: 13 } }, required: ["a"] },
                if: { properties: { a: { minimum: 100 } } },
                then: { properties: { big: { const: true } }, required: ["big"] },
                else: { properties: { big: { const: false } } },
                unevaluatedProperties: false,
            });

            a.expect(s.validate({ a: 2, b: "hi" }).valid).toBe(true);
            a.expect(s.validate({ a: 120, c: true, big: true }).valid).toBe(true);
            a.expect(s.validate({ a: 7, b: "mid" }).valid).toBe(false);
            a.expect(s.validate({ a: 13, b: "unlucky" }).valid).toBe(false);
            a.expect(s.validate({ a: 120, c: true }).valid).toBe(false);
            a.expect(s.validate({ a: 2, b: "hi", stray: 1 }).valid).toBe(false);
        });

        t.it("supports Schema.validate one-shot caching, rejects accessors without invoking getters", (a) => {
            const rawSchema = {
                type: "object",
                properties: {
                    secret: { type: "string" },
                },
                required: ["secret"],
            };
            a.expect(Schema.validate(rawSchema, { secret: "ok" }).valid).toBe(true);
            a.expect(Schema.validate(rawSchema, { secret: 123 }).valid).toBe(false);
            a.expect(Schema.validate("{\"type\":\"boolean\"}", true).valid).toBe(true);

            let getterCalls = 0;
            const withGetter = {};
            Object.defineProperty(withGetter, "secret", {
                enumerable: true,
                get() {
                    getterCalls++;
                    return "never-run";
                },
            });
            const accRes = Schema.validate(rawSchema, withGetter);
            a.expect(getterCalls).toBe(0);
            a.expect(accRes.valid).toBe(false);
            a.expect(accRes.errors.some((e) => e.keyword === "accessor")).toBe(true);
        });

        t.it("enforces regex backtracking budget on catastrophic pattern and handles hostile args", (a) => {
            const evil = Schema.compile({
                type: "string",
                pattern: "^(a+)+$",
            });
            a.throws(
                () => evil.validate("a".repeat(32) + "!"),
                { type: RangeError, message: /timed out/ }
            );

            a.throws(() => Schema.validate(null, {}), TypeError);
            a.throws(() => Schema.validate("{bad", {}), SyntaxError);

            verify.hostileArgs(a, (x) => Schema.validate(x, {}));
            verify.prototypeIntegrity(a, () => {
                Schema.validate({ type: "string" }, "hello");
            });
        });
    });

    c.fn("registerFormat", (t) => {
        t.it("registers a live custom format validator and refuses duplicate registration", (a) => {
            const fmtName = "dyna_fn_spec_hex4";
            const preCompiled = Schema.compile({ type: "string", format: fmtName });
            a.expect(preCompiled.validate("anything").valid).toBe(true);

            Schema.registerFormat(fmtName, (val) => /^[0-9a-f]{4}$/.test(val));

            a.expect(preCompiled.validate("dead").valid).toBe(true);
            const bad = preCompiled.validate("zzzz");
            a.expect(bad.valid).toBe(false);
            a.expect(bad.errors[0].keyword).toBe("format");

            const nonStr = Schema.compile({ format: fmtName });
            a.expect(nonStr.validate(1234).valid).toBe(true);

            a.throws(() => Schema.registerFormat(fmtName, () => true));
            a.throws(() => Schema.registerFormat("", () => true));
            a.throws(() => Schema.registerFormat("bad\0fmt", () => true));
            a.throws(() => Schema.registerFormat("dyna_fn_spec_nofn", 123), TypeError);

            verify.hostileArgs(a, (x) => Schema.registerFormat(x, () => true));
            verify.prototypeIntegrity(a, () => {
                preCompiled.validate("beef");
            });
        });
    });
});

m.run();

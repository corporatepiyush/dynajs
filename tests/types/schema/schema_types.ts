// tests/types/schema: compile-time contract of src/modules/schema/schema.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_runtime_probe.js.
import { Schema } from "dyna:schema";
import type { SchemaSource, SchemaResult } from "dyna:schema";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const src: SchemaSource = { type: "string", minLength: 1 };
const c = Schema.compile(src);
Schema.compile(true);
Schema.compile(c);
Schema.compile('{"type":"number"}');
const res: SchemaResult = c.validate("x");
assert<Eq<typeof res.valid, boolean>>();
Schema.validate(c, 1);
Schema.validate({ type: "number" }, 1);
Schema.validate(true, 1);
Schema.validate('{"type":"number"}', 1);
// @ts-expect-error a schema is an object, a boolean or JSON text (TypeError)
Schema.validate(5, 1);
// @ts-expect-error a schema is never null (TypeError)
Schema.validate(null, 1);
Schema.compile({ $ref: "http://x/a" }, { resources: { "http://x/a": { type: "number" }, "http://x/b": true }, baseUri: "http://x/", formats: "assertion" });
// @ts-expect-error a schema is an object, a boolean or JSON text (TypeError)
Schema.compile(5);
// @ts-expect-error a schema is never null (TypeError)
Schema.compile(null);
// @ts-expect-error a schema is never an array (TypeError)
Schema.compile([]);
// @ts-expect-error resources maps URI -> object or boolean schema (TypeError)
Schema.compile({}, { resources: "x" });
// @ts-expect-error resources is never null (TypeError)
Schema.compile({}, { resources: null });
// @ts-expect-error a resource is an object or boolean, never a number (TypeError)
Schema.compile({}, { resources: { "http://x/a": 5 } });
// @ts-expect-error formats is "registered", "annotation" or "assertion" (TypeError)
Schema.compile({}, { formats: "strict" });

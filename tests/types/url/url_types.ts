// tests/types/url: compile-time contract of src/modules/url/url.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_runtime_probe.js.
import { formEncode, formDecode } from "dyna:url";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

formEncode({ a: 1, b: "x y", c: true, d: null, e: undefined, f: 2n });
// @ts-expect-error a form object is an object (TypeError)
formEncode("x");
// @ts-expect-error a form object is an object, never null (TypeError)
formEncode(null);
// @ts-expect-error a Symbol cannot be converted to text (TypeError)
formEncode({ a: Symbol("s") });
const q = formDecode("a=1&a=2");
assert<Eq<typeof q, Record<string, string>>>();

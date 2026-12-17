// tests/types/validate: compile-time contract of src/modules/validate/validate.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_runtime_probe.js.
import * as v from "dyna:validate";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

assert<Eq<ReturnType<typeof v.IsEmail>, boolean>>();
v.IsEmail("a@b.c");
// @ts-expect-error validators take text (TypeError)
v.IsEmail(5);
// @ts-expect-error validators take text, never null (TypeError)
v.IsURL(null);
v.IsJWT("a.b.c", { algs: ["HS256"] });
// @ts-expect-error unknown option keys are TypeError
v.IsJWT("a", { x: 1 });
v.IsStrongPassword("Aa1!aaaa", { minLength: 8, minLower: 1, minUpper: 1, minDigits: 1, minSymbols: 1 });
// @ts-expect-error minLength is a number (TypeError)
v.IsStrongPassword("x", { minLength: "8" });
// @ts-expect-error unknown option keys are TypeError
v.IsStrongPassword("x", { z: 1 });

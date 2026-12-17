// tests/types/log: compile-time contract of src/modules/log/log.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_runtime_probe.js.
import { Logger } from "dyna:log";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const lg = new Logger({ level: "debug", name: "n", timestamp: "iso", base: { svc: "a", n: 1, tags: ["x"], nested: { ok: true, none: null } }, dest: (line) => void line });
const ch: Logger = lg.child({ id: 1, tags: ["a"] }, { level: "warn" });
assert<Eq<ReturnType<Logger["child"]>, Logger>>();
// @ts-expect-error a field value is JSON: a Date is not (it would print {})
lg.child({ when: new Date() });
// @ts-expect-error a field value is JSON: a function is not
new Logger({ base: { f: () => 1 } });
// @ts-expect-error an unknown level is RangeError
new Logger({ level: "loud" });
// @ts-expect-error the ctor bag is strict (TypeError)
new Logger({ nope: 1 });
// @ts-expect-error child's options take { level } only (TypeError)
lg.child({}, { fields: 1 });
void ch;

// tests/types/mathx: compile-time contract of src/modules/mathx/mathx.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_runtime_probe.js.
import { NDArray } from "dyna:mathx";
import type { NDList } from "dyna:mathx";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const a = new NDArray([[1, 2], [3, 4]]);
const l: NDList = a.toArray();
assert<Eq<ReturnType<NDArray["toArray"]>, NDList>>();
if (Array.isArray(l)) { const row = l[0]; if (Array.isArray(row)) { const n = row[0]; if (typeof n === "number") n.toFixed(); } }
else if (typeof l === "boolean") l.valueOf();
// @ts-expect-error toArray never returns a string
const bad: NDList = "x";
void bad;

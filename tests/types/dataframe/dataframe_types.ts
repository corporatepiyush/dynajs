// tests/types/dataframe: compile-time contract of src/modules/dataframe/dataframe.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_dataframe_probe.js.
import { DataFrame } from "dyna:dataframe";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const df = new DataFrame({ a: new Float64Array([1]) });
const f = df.FROM_RECORDS([{ a: 1, b: "x", c: null, d: undefined, e: true, g: 2n }]);
assert<Eq<typeof f, DataFrame>>();
// @ts-expect-error rows are an array (TypeError)
df.FROM_RECORDS({ a: 1 });
// @ts-expect-error a row is a plain object, never an array (TypeError)
df.FROM_RECORDS([[1, 2]]);

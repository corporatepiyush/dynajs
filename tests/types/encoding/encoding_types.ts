// tests/types/encoding: compile-time contract of src/modules/encoding/encoding.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { JSON5Parse } from "dyna:encoding";

const v: JSONValue = JSON5Parse("{a: 1, b: [NaN, 'x']}");
if (v !== null && typeof v === "object" && !Array.isArray(v)) { const a = v["a"]; if (typeof a === "number") a.toFixed(1); }
// @ts-expect-error JSON5 never yields undefined
const u: JSONValue = undefined;
// @ts-expect-error JSON5 never yields a function
const f: JSONValue = () => 1;
void u; void f;

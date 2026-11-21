// tests/types/json: compile-time contract of src/modules/json/json.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { Patch, Ndjson, JsonPatchOp } from "dyna:json";

const rows: JSONValue[] = Ndjson.parse("1\n{\"a\":2}\n");
const ops: JsonPatchOp[] = [
    { op: "add", path: "/a", value: 1 },
    { op: "remove", path: "/b" },
    { op: "move", from: "/c", path: "/d" },
    { op: "test", path: "/a", value: 1 },
];
Patch.apply({ a: 0 }, ops);
// @ts-expect-error add requires value
const noVal: JsonPatchOp = { op: "add", path: "/a" };
// @ts-expect-error copy requires from
const noFrom: JsonPatchOp = { op: "copy", path: "/a" };
// @ts-expect-error unknown op
const badOp: JsonPatchOp = { op: "merge", path: "/a" };
void rows; void noVal; void noFrom; void badOp;

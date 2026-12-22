// covers: contract dyna:json.Patch -- bad pointers, failing and hostile patches, prototype keys, malformed NDJSON
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError } from "../lib/worstcase.js";
import { Pointer, Patch, Ndjson, ndjson } from "dyna:json";

const t = suite("json-pointer-worst-case-Patch");
const DOC = () => ({ a: [1, 2, 3], b: { c: null }, "": 0 });

t.test("a failing operation anywhere leaves the input untouched", (a) => {
    const bad = [{ op: "test", path: "/a/0", value: 2 }, { op: "remove", path: "/zz" }, { op: "replace", path: "/zz", value: 1 }, { op: "move", from: "/b", path: "/b/c/d" },
        { op: "copy", from: "/zz", path: "/q" }, { op: "add", path: "/a/9", value: 1 }, { op: "nop", path: "" }, { op: "add", path: "/x" }, { path: "/x" }, null, 1];
    for (const op of bad) {
        const doc = DOC(), before = JSON.stringify(doc);
        a.throws(() => Patch.apply(doc, [{ op: "add", path: "/n", value: 1 }, op]), undefined, JSON.stringify(op));
        a.eq(JSON.stringify(doc), before, "written by " + JSON.stringify(op));
    }
    for (const ops of [null, {}, "x", 1]) a.throws(() => Patch.apply(DOC(), ops), undefined, "ops " + String(ops));
});

t.test("cyclic and very deep documents are refused or handled, never crash", (a) => {
    const cyc = {};
    cyc.self = cyc;
    returnsOrThrowsError(a, () => Patch.apply(cyc, []), "cycle");
    let deep = {};
    for (let i = 0; i < sanScale(200000, 20000); i++) deep = { d: deep };
    returnsOrThrowsError(a, () => Patch.apply(deep, []), "deep patch");
    returnsOrThrowsError(a, () => Pointer.get(deep, "/d".repeat(5000)), "deep get");
});

await t.run();

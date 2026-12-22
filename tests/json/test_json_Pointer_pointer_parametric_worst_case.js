// covers: contract dyna:json.Pointer -- bad pointers, failing and hostile patches, prototype keys, malformed NDJSON
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError } from "../lib/worstcase.js";
import { Pointer, Patch, Ndjson, ndjson } from "dyna:json";

const t = suite("json-pointer-worst-case-Pointer");
const DOC = () => ({ a: [1, 2, 3], b: { c: null }, "": 0 });

t.test("missing members, bad indices and bad syntax", (a) => {
    for (const p of ["/z", "/a/3", "/a/-1", "/a/01", "/a/1.0", "/a/ 1", "/a/-", "/b/c/d", "a", "/a~2", "/a~", "/a/4294967296", "/a/length"]) {
        a.throws(() => Pointer.get(DOC(), p), undefined, "get " + JSON.stringify(p));
        returnsOrThrowsError(a, () => Pointer.has(DOC(), p), "has " + p);
    }
    for (const bad of nonStrings()) a.throws(() => Pointer.get(DOC(), bad), TypeError, "pointer " + typeof bad);
    for (const s of ["~", "~2", "a~"]) a.throws(() => Pointer.unescape(s), undefined, s);
});

t.test("prototype-named pointers never touch a prototype", (a) => {
    for (const p of ["/__proto__/polluted", "/constructor/prototype/polluted", "/__proto__", "/toString/polluted"]) {
        returnsOrThrowsError(a, () => Pointer.set({}, p, 1), "set " + p);
        returnsOrThrowsError(a, () => Patch.apply({}, [{ op: "add", path: p, value: 1 }]), "patch " + p);
        a.eq(({}).polluted, undefined, p);
        a.eq(typeof ({}).toString, "function");
    }
    a.throws(() => Pointer.get({}, "/toString"), undefined, "inherited member is not a member");
});

await t.run();

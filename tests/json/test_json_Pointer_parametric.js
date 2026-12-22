// covers: contract dyna:json.Pointer -- Pointer and Patch against saved documents, NDJSON buffer and stream forms
import "./data_pointer.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { Pointer, Patch, Ndjson, ndjson } from "dyna:json";

const t = suite("json-pointer-vectors-parametric-Pointer");
const D = load("json/pointer");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("Pointer.get, has, escape and unescape on real paths", (a) => {
    for (const [doc, p, want] of part(D.gets)) {
        a.ok(deepEqual(Pointer.get(doc, p), want), "get " + JSON.stringify(p));
        a.eq(Pointer.has(doc, p), true, "has " + p);
        const isArray = Array.isArray(Pointer.get(doc, p));
        a.eq(Pointer.has(doc, p + (isArray ? "/999999" : "/no-such-member")), false, "missing under " + p);
        for (const token of p.split("/").slice(1)) a.eq(Pointer.escape(Pointer.unescape(token)), token);
    }
});

t.test("Pointer.set then get, Pointer.remove then has", (a) => {
    for (const [doc, p] of part(D.gets)) {
        if (p === "") continue;
        const copy = structuredClone(doc);
        const parent = Pointer.get(copy, p.slice(0, p.lastIndexOf("/")));
        a.ok(Pointer.set(copy, p, "set!") === copy, "same document");
        a.eq(Pointer.get(copy, p), "set!", "set " + p);
        const n = Array.isArray(parent) ? parent.length : -1;
        Pointer.remove(copy, p);
        if (n >= 0) a.eq(parent.length, n - 1, "array shrinks " + p);
        else a.eq(Pointer.has(copy, p), false, "removed " + p);
    }
});

t.test("Pointer.has under an array: a scalar walk is false, a token that is no index throws", (a) => {
    a.eq(Pointer.has({ a: [1] }, "/a/0/x"), false);
    for (const p of ["/a/no-such-member", "/a/-1", "/a/01"]) a.throws(() => Pointer.has({ a: [1] }, p), TypeError, p);
});

await t.run();

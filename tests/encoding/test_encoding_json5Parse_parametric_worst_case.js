// covers: contract dyna:encoding.json5Parse -- varint, JSON5, canonical JSON, JSONPath, detection and QR under hostile input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, nonByteSources, returnsOrThrowsError, throwingCoercer, hostileProxy, detachedView, guarded } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-formats-worst-case-json5Parse");

t.test("JSON5 and canonical JSON: cycles, depth, hooks and random text", (a) => {
    const cyc = {};
    cyc.c = cyc;
    for (const fn of ["json5Stringify", "stableStringify"]) {
        a.throws(() => E[fn](cyc), undefined, fn + " cycle");
        returnsOrThrowsError(a, () => E[fn]({ toJSON() { throw new Error("m"); } }), fn + " toJSON");
        returnsOrThrowsError(a, () => E[fn]({ get a() { throw new Error("m"); } }), fn + " getter");
        returnsOrThrowsError(a, () => E[fn](hostileProxy(new Error("m"))), fn + " proxy");
        returnsOrThrowsError(a, () => E[fn](1n), fn + " bigint");
        let deep = [];
        for (let i = 0; i < sanScale(100000, 10000); i++) deep = [deep];
        returnsOrThrowsError(a, () => E[fn](deep), fn + " deep");
    }
    a.ok(E.json5Parse("[".repeat(256) + "]".repeat(256)), "256 deep is allowed");
    a.throws(() => E.json5Parse("[".repeat(257) + "]".repeat(257)), RangeError);
    for (const bad of nonStrings()) returnsOrThrowsError(a, () => E.json5Parse(bad), "parse " + typeof bad);
    for (const s of inputs("encoding_formats/soup", sanScale(20000, 3000), (rng) => {
        const A = ["{", "}", "[", "]", ":", ",", "'", "\"", "\\", "/", "*", "a", "1", ".", "+", "-", "e", "x", "N", "I", " ", "\n", "\0", "\u2028", "\uD800"], H = [""];
        let s = H[rng.int(H.length)];
        for (let n = 0 + rng.int(16); n > 0; n--) s += A[rng.int(A.length)];
        return s;
    })) {
        returnsOrThrowsError(a, () => E.json5Parse(s), JSON.stringify(s));
        returnsOrThrowsError(a, () => new E.JSONPath("$" + s).all({ a: [1, 2] }), "path " + JSON.stringify(s));
    }
});

await t.run();

// covers: contract dyna:encoding.JSONPath -- varint, JSON5, canonical JSON, JSONPath, detection and QR under hostile input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, nonByteSources, returnsOrThrowsError, throwingCoercer, hostileProxy, detachedView, guarded } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-formats-worst-case-JSONPath");

t.test("JSONPath on cycles, deep documents, getters and long expressions", (a) => {
    const cyc = { a: 1 };
    cyc.c = cyc;
    returnsOrThrowsError(a, () => new E.JSONPath("$..a").all(cyc), "cycle");
    let deep = {};
    for (let i = 0; i < sanScale(100000, 10000); i++) deep = { a: deep };
    returnsOrThrowsError(a, () => new E.JSONPath("$..a").all(deep), "deep");
    returnsOrThrowsError(a, () => new E.JSONPath("$.a").all({ get a() { throw new Error("m"); } }), "getter");
    a.throws(() => new E.JSONPath("$." + "a".repeat(4095)), undefined, "4097 bytes");
    a.ok(new E.JSONPath("$." + "a".repeat(4094)), "4096 bytes");
    returnsOrThrowsError(a, () => new E.JSONPath(throwingCoercer(new Error("m"))), "coercer");
});

await t.run();

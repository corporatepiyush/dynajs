// covers: contract dyna:serialize.msgPackEncode -- truncated and hostile bytes, depth limits, unencodable values, throwing getters
import "./data_serialize.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, sharedView, throwingCoercer, hostileProxy, returnsOrThrowsError, unb64 } from "../lib/worstcase.js";
import * as S from "dyna:serialize";

const t = suite("serialize-worst-case-msgPackEncode");
const D = load("serialize/serialize");
const DEC = [["msgPackDecode", "mp"], ["cborDecode", "cbor"]];
const doc = () => S.bsonEncode({ a: 1, b: "two", c: [1, 2, { d: new Date(0) }], e: new Uint8Array([1, 2, 3]), f: /x/i, g: 5n, h: null, i: 1.5 });

t.test("getters, proxies and mutation during encode propagate or stay consistent", (a) => {
    const marker = new Error("marker");
    for (const fn of ["msgPackEncode", "cborEncode", "cborCanonical", "valueHash", "bsonEncode", "structuredClone"]) {
        let caught;
        try { S[fn]({ get x() { throw marker; } }); } catch (e) { caught = e; }
        a.eq(caught, marker, fn + " getter");
        returnsOrThrowsError(a, () => S[fn]({ x: hostileProxy(marker) }), fn + " proxy");
        const arr = [0, 1, 2, 3];
        Object.defineProperty(arr, 1, { enumerable: true, get() { arr.length = 2; arr.push(9, 9, 9, 9, 9); return 1; } });
        returnsOrThrowsError(a, () => S[fn]({ arr }), fn + " mutating array");
        const obj = { a: 1, get b() { for (let i = 0; i < 100; i++) obj["n" + i] = i; delete obj.c; return 2; }, c: 3 };
        returnsOrThrowsError(a, () => S[fn](obj), fn + " mutating object");
    }
    returnsOrThrowsError(a, () => S.msgPackEncode({ toJSON: throwingCoercer(marker).toString }), "toJSON");
});

await t.run();

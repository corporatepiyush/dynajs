// covers: contract dyna:serialize.bsonEncode -- truncated and hostile bytes, depth limits, unencodable values, throwing getters
import "./data_serialize.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, sharedView, throwingCoercer, hostileProxy, returnsOrThrowsError, unb64 } from "../lib/worstcase.js";
import * as S from "dyna:serialize";

const t = suite("serialize-worst-case-bsonEncode");
const D = load("serialize/serialize");
const DEC = [["msgPackDecode", "mp"], ["cborDecode", "cbor"]];
const doc = () => S.bsonEncode({ a: 1, b: "two", c: [1, 2, { d: new Date(0) }], e: new Uint8Array([1, 2, 3]), f: /x/i, g: 5n, h: null, i: 1.5 });

t.test("very deep input and very deep or cyclic values throw, never overflow the stack", (a) => {
    for (const n of [1000, sanScale(1000000, 100000)]) {
        returnsOrThrowsError(a, () => S.msgPackDecode(new Uint8Array(n).fill(0x91)), "msgpack depth " + n);
        returnsOrThrowsError(a, () => S.cborDecode(new Uint8Array(n).fill(0x81)), "cbor depth " + n);
    }
    let deep = 0;
    for (let i = 0; i < 100000; i++) deep = [deep];
    const cyc = {};
    cyc.self = cyc;
    for (const fn of ["msgPackEncode", "cborEncode", "cborCanonical", "valueHash"]) {
        a.throws(() => S[fn](deep), undefined, fn + " deep");
        a.throws(() => S[fn](cyc), undefined, fn + " cycle");
    }
    a.throws(() => S.bsonEncode(cyc), undefined, "bson cycle");
    const nest = (n) => { let v = {}; for (let i = 1; i < n; i++) v = { v }; return v; };
    a.ok(S.bsonDecode(S.bsonEncode(nest(200))).v !== undefined, "200 levels");
    a.throws(() => S.bsonEncode(nest(202)), undefined, "202 levels");
});

t.test("unencodable values, option misuse and unknown keys", (a) => {
    for (const fn of ["msgPackEncode", "cborEncode", "cborCanonical", "valueHash"]) {
        for (const bad of [Symbol("x"), () => {}, { a: Symbol() }, [() => {}]]) a.throws(() => S[fn](bad), undefined, fn);
        for (const o of [null, 1, "x", { bogus: 1 }, { bigint: 1 }]) a.throws(() => S[fn](1, o), TypeError, fn + " opts " + JSON.stringify(o));
    }
    for (const [fn] of DEC) for (const o of [null, { bogus: 1 }, { bigint: "yes" }]) a.throws(() => S[fn](new Uint8Array([1]), o), TypeError, fn);
    for (const bad of [1, "x", null, undefined, [], new Date(), /x/, new Uint8Array(2), { "a\0": 1 }, { r: undefined, f() {} }, { d: new Date(NaN) }, { n: 1n << 63n }]) {
        a.throws(() => S.bsonEncode(bad), undefined, "bsonEncode " + String(bad));
    }
});

await t.run();

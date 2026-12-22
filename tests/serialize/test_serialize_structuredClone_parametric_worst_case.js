// covers: contract dyna:serialize.structuredClone -- truncated and hostile bytes, depth limits, unencodable values, throwing getters
import "./data_serialize.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, sharedView, throwingCoercer, hostileProxy, returnsOrThrowsError, unb64 } from "../lib/worstcase.js";
import * as S from "dyna:serialize";

const t = suite("serialize-worst-case-structuredClone");
const D = load("serialize/serialize");
const DEC = [["msgPackDecode", "mp"], ["cborDecode", "cbor"]];
const doc = () => S.bsonEncode({ a: 1, b: "two", c: [1, 2, { d: new Date(0) }], e: new Uint8Array([1, 2, 3]), f: /x/i, g: 5n, h: null, i: 1.5 });

t.test("constructors of the BSON types reject bad values", (a) => {
    for (const bad of ["", "zz".repeat(12), "a".repeat(23), "a".repeat(25), new Uint8Array(11), new Uint8Array(13), 1, {}, null]) a.throws(() => new S.ObjectId(bad), TypeError, "ObjectId " + String(bad));
    for (const bad of [{ t: -1, i: 0 }, { t: 2 ** 32, i: 0 }, { t: 0, i: 1.5 }, -1n, 1n << 64n]) a.throws(() => new S.Timestamp(bad), undefined, "Timestamp");
    for (const bad of ["", "x", "1.2.3", "1".repeat(35), "1E6145", "1E-6177"]) a.throws(() => new S.Decimal128(bad), undefined, "Decimal128 " + bad);
    for (const st of [-1, 256, 1.5]) a.throws(() => new S.Binary(new Uint8Array(1), st), undefined, "subType " + st);
    a.throws(() => new S.BSONRegExp("a\0"), undefined);
    for (const bad of [Symbol("x"), () => {}, new WeakMap(), new Proxy({}, {}), Promise.resolve()]) a.throws(() => S.structuredClone(bad), undefined, "clone " + typeof bad);
    const buf = new ArrayBuffer(8);
    a.throws(() => S.structuredClone(buf, { transfer: [buf, buf] }), undefined, "duplicate transfer");
    a.eq(buf.byteLength, 8, "a failed clone detaches nothing");
    S.structuredClone(buf, { transfer: [buf] });
    a.eq(buf.byteLength, 0);
});

await t.run();

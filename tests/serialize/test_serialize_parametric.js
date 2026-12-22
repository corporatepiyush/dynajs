// covers: contract dyna:serialize.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as S from "dyna:serialize";

const t = suite("serialize-parametric");
const tr = createTracker("serialize");

function bytesEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

t.test("MessagePack, CBOR, cborCanonical, and valueHash round-trips & bigint policy", (a) => {
    const rng = makeRng(2501);
    const values = [
        null, true, false, 0, -1, 42, -32768, 65535, 0x7fffffff, -0x80000000,
        3.14159, -0, Infinity, -Infinity, "", "hello café 日本語 🚀",
        new Uint8Array([0, 1, 2, 255]), [], [1, "a", true, null],
        { a: 1, b: [2, 3], c: { nested: "ok" } },
    ];
    for (const v of values) {
        const mp = S.msgPackEncode(v);
        a.deep(S.msgPackDecode(mp), v);
        const cb = S.cborEncode(v);
        a.deep(S.cborDecode(cb), v);
        const cbc = S.cborCanonical(v);
        a.deep(S.cborDecode(cbc), v);
        const vh = S.valueHash(v);
        a.eq(vh.length, 16);
        a.match(vh, /^[0-9a-f]{16}$/);
        tr.hitN("roundtrip", 4, "msgpack/cbor/valueHash");
    }

    const bi60 = 1n << 60n;
    const mpBi = S.msgPackEncode(bi60, { bigint: true });
    a.eq(S.msgPackDecode(mpBi, { bigint: true }), bi60);
    a.eq(typeof S.msgPackDecode(mpBi, { bigint: false }), "number");
    a.throws(() => S.msgPackEncode(1n << 80n), RangeError);

    const huge = 1n << 120n;
    const negHuge = -(1n << 120n);
    a.eq(S.cborDecode(S.cborEncode(huge, { bigint: true }), { bigint: true }), huge);
    a.eq(S.cborDecode(S.cborEncode(negHuge, { bigint: true }), { bigint: true }), negHuge);

    a.ok(bytesEq(S.cborCanonical({ b: 1, a: 2 }), S.cborCanonical({ a: 2, b: 1 })));
    a.eq(S.valueHash({ b: 1, a: 2 }), S.valueHash({ a: 2, b: 1 }));
    a.eq(S.valueHash(2 ** 60), S.valueHash(2n ** 60n));
    a.ne(S.valueHash(2 ** 60, { bigint: true }), S.valueHash(2n ** 60n, { bigint: true }));

    for (const fn of [S.msgPackEncode, S.cborEncode, S.cborCanonical, S.valueHash]) {
        a.throws(() => fn({ f: () => {} }), Error);
        a.throws(() => fn({ s: Symbol("x") }), Error);
        a.throws(() => fn(1, null), TypeError);
        a.throws(() => fn(1, { bogus: 1 }), TypeError);
    }
    tr.hitN("edge", 12, "codec.policies");

    const iters = sanScale(120, 45);
    for (let i = 0; i < iters; i++) {
        const obj = {
            i: rng.range(-100000, 100000),
            f: rng.float() * 100 - 50,
            s: rng.ascii(rng.range(0, 20)),
            b: rng.bytes(rng.range(0, 16)),
            xs: [rng.bool(), null, rng.int(50)],
        };
        a.deep(S.msgPackDecode(S.msgPackEncode(obj)), obj);
        a.deep(S.cborDecode(S.cborEncode(obj)), obj);
        a.eq(S.valueHash(obj), S.valueHash({ xs: obj.xs, b: obj.b, s: obj.s, f: obj.f, i: obj.i }));
        tr.hitN("random", 3, "codec.random");
    }
});

t.test("BSON encode/decode and BSON types (ObjectId, Timestamp, Decimal128, Binary, BSONRegExp, MinKey, MaxKey, Code)", (a) => {
    const oid1 = new S.ObjectId();
    const oidHex = oid1.toHexString();
    a.eq(oidHex.length, 24);
    a.eq(oid1.toString(), oidHex);
    a.eq(oid1.toJSON(), oidHex);
    a.eq(oid1.id.length, 12);
    a.ok(oid1.getTimestamp() instanceof Date);
    const oid2 = new S.ObjectId(oidHex);
    const oid3 = new S.ObjectId(oid1.id);
    const oid4 = new S.ObjectId(oid1);
    a.eq(oid1.equals(oid2), true);
    a.eq(oid1.equals(oidHex), true);
    a.eq(oid3.equals(oid4), true);
    a.eq(S.ObjectId.isValid(oidHex), true);
    a.eq(S.ObjectId.isValid("nope"), false);
    a.eq(S.ObjectId.isValid(undefined), false);
    const oidT = S.ObjectId.createFromTime(1700000000);
    a.eq(Math.floor(oidT.getTimestamp().getTime() / 1000), 1700000000);

    const ts1 = new S.Timestamp({ t: 1700000000, i: 7 });
    a.eq(ts1.t, 1700000000);
    a.eq(ts1.i, 7);
    a.eq(ts1.toString(), "Timestamp(1700000000, 7)");
    a.deep(ts1.toJSON(), { $timestamp: { t: 1700000000, i: 7 } });
    const ts2 = new S.Timestamp((1700000000n << 32n) | 7n);
    a.eq(ts2.t, 1700000000);
    a.eq(ts2.i, 7);

    const dec = new S.Decimal128("123.450");
    a.eq(dec.toString(), "123.450");
    a.deep(dec.toJSON(), { $numberDecimal: "123.450" });
    a.near(dec.toNumber(), 123.45, 1e-12);
    a.throws(() => new S.Decimal128("bad"), TypeError);

    const bin = new S.Binary(new Uint8Array([1, 2, 3, 4]), 4);
    a.eq(bin.subType, 4);
    a.eq(bin.length, 4);
    a.ok(bytesEq(bin.buffer, new Uint8Array([1, 2, 3, 4])));

    const bre = new S.BSONRegExp("abc", "ix");
    a.eq(bre.pattern, "abc");
    a.eq(bre.options, "ix");
    a.throws(() => new S.BSONRegExp("a\0b", ""), Error);

    const mink = new S.MinKey(), maxk = new S.MaxKey(), code = new S.Code("function(){return 1;}");
    a.deep(mink.toJSON(), { $minKey: 1 });
    a.deep(maxk.toJSON(), { $maxKey: 1 });
    a.eq(code.code, "function(){return 1;}");

    const doc = {
        i32: 42,
        dbl: 3.5,
        i64: 9007199254740993n,
        str: "hello",
        bool: true,
        nil: null,
        dt: new Date("2026-01-02T03:04:05.000Z"),
        re: /foo\d+/im,
        raw: new Uint8Array([9, 8, 7]),
        oid: oid1,
        ts: ts1,
        dec,
        bin,
        bre,
        mink,
        maxk,
        code,
        arr: [1, "x", null],
        sub: { k: "v" },
    };
    const encoded = S.bsonEncode(doc);
    const decoded = S.bsonDecode(encoded);
    a.eq(decoded.i32, 42);
    a.eq(decoded.dbl, 3.5);
    a.eq(decoded.i64, 9007199254740993n);
    a.eq(decoded.str, "hello");
    a.eq(decoded.bool, true);
    a.eq(decoded.nil, null);
    a.eq(decoded.dt.getTime(), doc.dt.getTime());
    a.ok(decoded.re instanceof RegExp && decoded.re.source === doc.re.source);
    a.ok(bytesEq(decoded.raw, doc.raw));
    a.ok(decoded.oid instanceof S.ObjectId && decoded.oid.equals(oid1));
    a.ok(decoded.ts instanceof S.Timestamp && decoded.ts.t === ts1.t && decoded.ts.i === ts1.i);
    a.ok(decoded.dec instanceof S.Decimal128 && decoded.dec.toString() === "123.450");
    a.ok(decoded.bin instanceof S.Binary && decoded.bin.subType === 4 && bytesEq(decoded.bin.buffer, bin.buffer));
    a.ok(decoded.bre instanceof S.BSONRegExp && decoded.bre.pattern === "abc" && decoded.bre.options === "ix");
    a.ok(decoded.mink instanceof S.MinKey);
    a.ok(decoded.maxk instanceof S.MaxKey);
    a.ok(decoded.code instanceof S.Code && decoded.code.code === code.code);
    a.deep(decoded.arr, [1, "x", null]);
    a.deep(decoded.sub, { k: "v" });

    a.throws(() => S.bsonEncode([1, 2]), TypeError);
    a.throws(() => S.bsonDecode(new Uint8Array([1, 2, 3])), TypeError);
    tr.hitN("roundtrip", 24, "BSON");

    const rng = makeRng(2502);
    for (let i = 0; i < sanScale(80, 30); i++) {
        const d = { a: rng.range(-10000, 10000), b: rng.ascii(rng.range(0, 16)), c: rng.bytes(rng.range(0, 12)), id: new S.ObjectId() };
        const dec2 = S.bsonDecode(S.bsonEncode(d));
        a.eq(dec2.a, d.a);
        a.eq(dec2.b, d.b);
        a.ok(bytesEq(dec2.c, d.c));
        a.ok(dec2.id.equals(d.id));
        tr.hit("random", "bson.roundtrip");
    }
});

t.test("structuredClone cycles, shared refs, transfer, collections, and errors", (a) => {
    const cyc = { a: 1, m: new Map([["k", 2]]), s: new Set([3, 4]), d: new Date(1700000000000) };
    cyc.self = cyc;
    const cl = S.structuredClone(cyc);
    a.eq(cl.a, 1);
    a.eq(cl.self, cl);
    a.ne(cl, cyc);
    a.eq(cl.m.get("k"), 2);
    a.eq(cl.s.has(4), true);
    a.eq(cl.d.getTime(), 1700000000000);

    const ab = new ArrayBuffer(8);
    new Uint8Array(ab).set([1, 2, 3, 4, 5, 6, 7, 8]);
    const moved = S.structuredClone(ab, { transfer: [ab] });
    a.eq(ab.byteLength, 0);
    a.eq(moved.byteLength, 8);
    a.eq(new Uint8Array(moved)[7], 8);

    a.throws(() => S.structuredClone(() => {}), Error);
    a.throws(() => S.structuredClone(Symbol("s")), Error);
    tr.hitN("edge", 8, "structuredClone");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

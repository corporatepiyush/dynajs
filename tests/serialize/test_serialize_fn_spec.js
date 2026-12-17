// covers: contract dyna:serialize.* -- function-level spec for CBOR, MessagePack, BSON, and structured clone
import {
    MsgPackEncode,
    MsgPackDecode,
    CBOREncode,
    CBORDecode,
    CBORCanonical,
    ValueHash,
    BSONEncode,
    BSONDecode,
    ObjectId,
    Timestamp,
    Decimal128,
    Binary,
    BSONRegExp,
    MinKey,
    MaxKey,
    Code,
    structuredClone as serializeStructuredClone,
} from "dyna:serialize";
import { describeModule, gen, verify } from "dyna:test";

const m = describeModule("dyna:serialize");
const u8 = (arr) => new Uint8Array(arr);

function hexOf(bytes) {
    return Array.from(bytes, (b) => b.toString(16).padStart(2, "0")).join("");
}

function sameValueOrStruct(a, b) {
    if (Object.is(a, b)) return true;
    if (a === null || b === null || typeof a !== "object" || typeof b !== "object") return false;
    if (a instanceof Uint8Array && b instanceof Uint8Array) {
        if (a.length !== b.length) return false;
        for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
        return true;
    }
    if (a instanceof Date && b instanceof Date) return Object.is(a.getTime(), b.getTime());
    if (a instanceof RegExp && b instanceof RegExp) return a.source === b.source && a.flags === b.flags;
    if (Array.isArray(a) && Array.isArray(b)) {
        if (a.length !== b.length) return false;
        for (let i = 0; i < a.length; i++) if (!sameValueOrStruct(a[i], b[i])) return false;
        return true;
    }
    if (Array.isArray(a) !== Array.isArray(b)) return false;
    const ka = Object.keys(a);
    const kb = Object.keys(b);
    if (ka.length !== kb.length) return false;
    for (const k of ka) {
        if (!Object.prototype.hasOwnProperty.call(b, k)) return false;
        if (!sameValueOrStruct(a[k], b[k])) return false;
    }
    return true;
}

const richCodecValueGen = {
    generate(rng, depth = 0) {
        const maxKind = depth >= 2 ? 7 : 9;
        const k = rng.int(0, maxKind);
        if (k === 0) return null;
        if (k === 1) return rng.bool(0.5);
        if (k === 2) return rng.int(-100000, 100000);
        if (k === 3) return rng.pick([NaN, Infinity, -Infinity, -0, 0, 0.5, -1.25, 3.141592653589793]);
        if (k === 4) return rng.utf8(0, 16);
        if (k === 5) return rng.bytes(0, 16);
        if (k === 6) return BigInt(rng.int(-100000, 100000)) * 1000000000000n;
        if (k === 7) return rng.ascii(0, 10);
        if (k === 8) {
            const len = rng.int(0, 4);
            const arr = [];
            for (let i = 0; i < len; i++) arr.push(this.generate(rng, depth + 1));
            return arr;
        }
        const len = rng.int(0, 4);
        const obj = {};
        for (let i = 0; i < len; i++) obj["k" + i] = this.generate(rng, depth + 1);
        return obj;
    },
    shrink(v) {
        if (Array.isArray(v) && v.length > 0) return [[], v.slice(0, Math.floor(v.length / 2))];
        return [];
    },
};

const bsonDocGen = {
    generate(rng) {
        const doc = {
            i32: rng.int(-2147483648, 2147483647),
            dbl: rng.pick([0.25, -1.5, NaN, Infinity, -Infinity, -0]),
            i64: BigInt(rng.int(-1000000, 1000000)) * 1000000000n,
            flag: rng.bool(0.5),
            nil: null,
            str: rng.utf8(0, 20),
            bin: rng.bytes(0, 16),
            dt: new Date(rng.int(0, 2000000000) * 1000),
            arr: [rng.int(-50, 50), rng.ascii(0, 8), null],
            nested: { a: rng.int(0, 100), b: rng.bool(0.5) },
        };
        return doc;
    },
    shrink() {
        return [];
    },
};

const jsonLikeNoNegZero = (a, b) => sameValueOrStruct(a, b);

function makeNestedMsgPackArray(depth) {
    const out = new Uint8Array(depth + 1);
    for (let i = 0; i < depth; i++) out[i] = 0x91;
    out[depth] = 0xc0;
    return out;
}

function makeNestedCborArray(depth) {
    const out = new Uint8Array(depth + 1);
    for (let i = 0; i < depth; i++) out[i] = 0x81;
    out[depth] = 0xf6;
    return out;
}

function makeNestedBsonDoc(depth) {
    let cur = u8([0x05, 0x00, 0x00, 0x00, 0x00]);
    for (let i = 0; i < depth; i++) {
        const total = 4 + 1 + 2 + cur.length + 1;
        const next = new Uint8Array(total);
        const dv = new DataView(next.buffer);
        dv.setInt32(0, total, true);
        next[4] = 0x03;
        next[5] = 0x61;
        next[6] = 0x00;
        next.set(cur, 7);
        next[total - 1] = 0x00;
        cur = next;
    }
    return cur;
}

// ============================================================================
// MsgPackEncode & MsgPackDecode
// ============================================================================
m.fn("MsgPackEncode", (t) => {
    t.it("encodes primitives, binary, BigInt, special floats, and lone surrogates per contract", (a) => {
        a.expect(hexOf(MsgPackEncode(null))).toBe("c0");
        a.expect(hexOf(MsgPackEncode(false))).toBe("c2");
        a.expect(hexOf(MsgPackEncode(true))).toBe("c3");
        a.expect(hexOf(MsgPackEncode(42))).toBe("2a");
        a.expect(hexOf(MsgPackEncode(-1))).toBe("ff");

        const negZero = MsgPackEncode(-0);
        a.expect(negZero[0]).toBe(0xcb);
        a.expect(Object.is(MsgPackDecode(negZero), -0)).toBe(true);

        a.expect(Number.isNaN(MsgPackDecode(MsgPackEncode(NaN)))).toBe(true);
        a.expect(MsgPackDecode(MsgPackEncode(Infinity))).toBe(Infinity);
        a.expect(MsgPackDecode(MsgPackEncode(-Infinity))).toBe(-Infinity);

        const bin = u8([0xde, 0xad, 0xbe, 0xef]);
        a.expect(MsgPackDecode(MsgPackEncode(bin))).toEqual(bin);

        // Lone surrogate normalizes to U+FFFD
        a.expect(MsgPackDecode(MsgPackEncode("\ud800"))).toBe("\ufffd");

        // BigInt in int64/uint64 range succeeds; outside throws RangeError
        const maxU64 = (1n << 64n) - 1n;
        const minI64 = -(1n << 63n);
        a.expect(MsgPackDecode(MsgPackEncode(maxU64), { bigint: true })).toBe(maxU64);
        a.expect(MsgPackDecode(MsgPackEncode(minI64), { bigint: true })).toBe(minI64);
        a.expect(() => MsgPackEncode(1n << 64n)).toThrow(RangeError);
        a.expect(() => MsgPackEncode(-(1n << 63n) - 1n)).toThrow(RangeError);

        // bigint:true encodes large Number integers beyond 2^53-1 as float64
        const bigNum = 2 ** 60;
        const asFloat = MsgPackEncode(bigNum, { bigint: true });
        a.expect(asFloat[0]).toBe(0xcb);
        a.expect(typeof MsgPackDecode(asFloat, { bigint: true })).toBe("number");
        a.expect(typeof MsgPackDecode(MsgPackEncode(bigNum), { bigint: true })).toBe("bigint");
    });

    t.it("refuses symbols, functions, and invalid CodecOptions", (a) => {
        a.expect(() => MsgPackEncode(Symbol("x"))).toThrow();
        a.expect(() => MsgPackEncode(() => {})).toThrow();
        a.expect(() => MsgPackEncode(1, null)).toThrow(TypeError);
        a.expect(() => MsgPackEncode(1, "bad")).toThrow(TypeError);
        a.expect(() => MsgPackEncode(1, { unknown: true })).toThrow(TypeError);
        a.expect(() => MsgPackEncode(1, { bigint: 1 })).toThrow(TypeError);
    });

    t.it("roundtrips gen.json() and rich values with MsgPackDecode", (a) => {
        verify.roundtrip(a, {
            encode: (v) => MsgPackEncode(v),
            decode: (b) => MsgPackDecode(b),
            gen: gen.json({ maxDepth: 3 }),
            trials: 80,
            seed: 1001,
            compare: jsonLikeNoNegZero,
        });
        verify.roundtrip(a, {
            encode: (v) => MsgPackEncode(v, { bigint: true }),
            decode: (b) => MsgPackDecode(b, { bigint: true }),
            gen: richCodecValueGen,
            trials: 80,
            seed: 1002,
            compare: (got, want) => {
                if (typeof want === "bigint" && want >= -9007199254740991n && want <= 9007199254740991n) {
                    return got === Number(want);
                }
                return sameValueOrStruct(got, want);
            },
        });
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => MsgPackEncode(1, x));
        verify.prototypeIntegrity(a, () => {
            MsgPackEncode({ a: 1, b: [true, "ok"] });
        });
    });
});

m.fn("MsgPackDecode", (t) => {
    t.it("replaces invalid UTF-8 with U+FFFD and enforces strict CodecOptions", (a) => {
        // fixstr len 2 with invalid UTF-8 bytes 0xff 0xfe
        const decoded = MsgPackDecode(u8([0xa2, 0xff, 0xfe]));
        a.expect(decoded).toBe("\ufffd\ufffd");

        a.expect(() => MsgPackDecode(u8([0xc0]), null)).toThrow(TypeError);
        a.expect(() => MsgPackDecode(u8([0xc0]), { extra: 1 })).toThrow(TypeError);
        a.expect(() => MsgPackDecode(u8([0xc0]), { bigint: "yes" })).toThrow(TypeError);
    });

    t.it("rejects truncated, malformed, trailing-byte, and depth-bomb payloads", (a) => {
        verify.rejectsAll(a, (raw) => MsgPackDecode(raw), [
            u8([]),
            // 0xc1 is never-used in MessagePack
            u8([0xc1]),
            // Truncated uint32
            u8([0xce, 0x01, 0x02]),
            // Truncated float64
            u8([0xcb, 0x00, 0x00, 0x00]),
            // Truncated str32 claiming 1 GiB
            u8([0xdb, 0x40, 0x00, 0x00, 0x00, 0x41]),
            // Truncated bin32 claiming 1 GiB
            u8([0xc6, 0x40, 0x00, 0x00, 0x00, 0x00]),
            // Truncated array32 bomb claiming 0x7fffffff elements
            u8([0xdd, 0x7f, 0xff, 0xff, 0xff]),
            // Truncated map32 bomb claiming 0x7fffffff pairs
            u8([0xdf, 0x7f, 0xff, 0xff, 0xff]),
            // Trailing garbage byte
            u8([0xc0, 0xc0]),
            // Deeply nested array bomb
            makeNestedMsgPackArray(512),
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => MsgPackDecode(x));
        verify.prototypeIntegrity(a, () => {
            MsgPackDecode(MsgPackEncode({ x: 1, y: "z" }));
        });
    });
});

// ============================================================================
// CBOREncode, CBORDecode, CBORCanonical, ValueHash
// ============================================================================
m.fn("CBOREncode", (t) => {
    t.it("encodes RFC 8949 values, huge tag 2/3 bignums, special floats, and lone surrogates", (a) => {
        a.expect(hexOf(CBOREncode(0))).toBe("00");
        a.expect(hexOf(CBOREncode(-1))).toBe("20");
        a.expect(hexOf(CBOREncode(null))).toBe("f6");
        a.expect(hexOf(CBOREncode(true))).toBe("f5");
        a.expect(hexOf(CBOREncode(false))).toBe("f4");

        // Tag 2 positive bignum and Tag 3 negative bignum beyond 64-bit
        const posBig = 1n << 128n;
        const negBig = -(1n << 128n) - 5n;
        const encPos = CBOREncode(posBig);
        const encNeg = CBOREncode(negBig);
        a.expect(encPos[0]).toBe(0xc2);
        a.expect(encNeg[0]).toBe(0xc3);
        a.expect(CBORDecode(encPos, { bigint: true })).toBe(posBig);
        a.expect(CBORDecode(encNeg, { bigint: true })).toBe(negBig);

        // Special floats and lone surrogate
        a.expect(Number.isNaN(CBORDecode(CBOREncode(NaN)))).toBe(true);
        a.expect(CBORDecode(CBOREncode(Infinity))).toBe(Infinity);
        a.expect(CBORDecode(CBOREncode(-Infinity))).toBe(-Infinity);
        a.expect(Object.is(CBORDecode(CBOREncode(-0)), -0)).toBe(true);
        a.expect(CBORDecode(CBOREncode("\udc00"))).toBe("\ufffd");

        // Refuses symbols, functions, and invalid CodecOptions
        a.expect(() => CBOREncode(Symbol("s"))).toThrow();
        a.expect(() => CBOREncode(() => {})).toThrow();
        a.expect(() => CBOREncode(1, null)).toThrow(TypeError);
        a.expect(() => CBOREncode(1, { bad: 1 })).toThrow(TypeError);
        a.expect(() => CBOREncode(1, { bigint: "true" })).toThrow(TypeError);
    });

    t.it("roundtrips gen.json() and rich values with CBORDecode", (a) => {
        verify.roundtrip(a, {
            encode: (v) => CBOREncode(v),
            decode: (b) => CBORDecode(b),
            gen: gen.json({ maxDepth: 3 }),
            trials: 80,
            seed: 2001,
            compare: jsonLikeNoNegZero,
        });
        verify.roundtrip(a, {
            encode: (v) => CBOREncode(v, { bigint: true }),
            decode: (b) => CBORDecode(b, { bigint: true }),
            gen: richCodecValueGen,
            trials: 80,
            seed: 2002,
            compare: (got, want) => {
                if (typeof want === "bigint" && want >= -9007199254740991n && want <= 9007199254740991n) {
                    return got === Number(want);
                }
                return sameValueOrStruct(got, want);
            },
        });
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => CBOREncode(1, x));
        verify.prototypeIntegrity(a, () => {
            CBOREncode({ k: [1, 2, 3], b: u8([1, 2]) });
        });
    });
});

m.fn("CBORDecode", (t) => {
    t.it("decodes major type 1 down to -2^64 and tag 2/3 bignums in both modes", (a) => {
        // Major type 1 with 8-byte arg 0xffffffffffffffff -> -2^64
        const neg2p64 = u8([0x3b, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff]);
        a.expect(CBORDecode(neg2p64, { bigint: true })).toBe(-(1n << 64n));
        a.expect(typeof CBORDecode(neg2p64)).toBe("number");

        // Tag 2 huge bignum beyond double range -> Infinity in default mode
        const huge = CBOREncode(1n << 1200n);
        a.expect(CBORDecode(huge)).toBe(Infinity);
        a.expect(CBORDecode(huge, { bigint: true })).toBe(1n << 1200n);

        // Strict options
        a.expect(() => CBORDecode(u8([0x00]), null)).toThrow(TypeError);
        a.expect(() => CBORDecode(u8([0x00]), { foo: 1 })).toThrow(TypeError);
    });

    t.it("rejects truncated, malformed, invalid bignum tag, and depth-bomb payloads", (a) => {
        verify.rejectsAll(a, (raw) => CBORDecode(raw), [
            u8([]),
            // Reserved additional info 28
            u8([0x1c]),
            // Truncated uint64
            u8([0x1b, 0x00, 0x01, 0x02]),
            // Truncated byte string claiming 1 GiB
            u8([0x5a, 0x40, 0x00, 0x00, 0x00, 0x01]),
            // Truncated array bomb claiming 0x7fffffff items
            u8([0x9a, 0x7f, 0xff, 0xff, 0xff]),
            // Truncated map bomb claiming 0x7fffffff pairs
            u8([0xba, 0x7f, 0xff, 0xff, 0xff]),
            // Tag 2 wrapping a non-byte-string (integer 1)
            u8([0xc2, 0x01]),
            // Tag 3 wrapping an indefinite-length byte string
            u8([0xc3, 0x5f, 0x41, 0x01, 0xff]),
            // Trailing extra item
            u8([0x00, 0x00]),
            // Deeply nested array bomb
            makeNestedCborArray(512),
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => CBORDecode(x));
        verify.prototypeIntegrity(a, () => {
            CBORDecode(CBOREncode({ ok: true }));
        });
    });
});

m.fn("CBORCanonical", (t) => {
    t.it("produces identical bytes regardless of object key insertion order and honors CodecOptions", (a) => {
        const a1 = { z: 1, a: 2, aa: 3, b: 4 };
        const a2 = { b: 4, aa: 3, a: 2, z: 1 };
        const c1 = CBORCanonical(a1);
        const c2 = CBORCanonical(a2);
        a.expect(c1).toEqual(c2);
        a.expect(CBORDecode(c1)).toEqual(a1);

        // bigint:true option differentiates 2**60 from 2n**60n
        const nBytes = CBORCanonical(2 ** 60, { bigint: true });
        const bBytes = CBORCanonical(2n ** 60n, { bigint: true });
        a.expect(hexOf(nBytes)).not.toBe(hexOf(bBytes));

        a.expect(() => CBORCanonical(1, { bad: true })).toThrow(TypeError);
    });

    t.it("roundtrips gen.json() with CBORDecode", (a) => {
        verify.roundtrip(a, {
            encode: (v) => CBORCanonical(v),
            decode: (b) => CBORDecode(b),
            gen: gen.json({ maxDepth: 3 }),
            trials: 60,
            seed: 2003,
            compare: jsonLikeNoNegZero,
        });
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => CBORCanonical(1, x));
        verify.prototypeIntegrity(a, () => {
            CBORCanonical({ b: 2, a: 1 });
        });
    });
});

m.fn("ValueHash", (t) => {
    t.it("returns 16 lowercase hex chars, is key-order invariant, and honors bigint mode", (a) => {
        const h1 = ValueHash({ b: 2, a: 1 });
        const h2 = ValueHash({ a: 1, b: 2 });
        a.expect(h1).toMatch(/^[0-9a-f]{16}$/);
        a.expect(h1).toBe(h2);

        // Lone surrogate hashes identically to U+FFFD
        a.expect(ValueHash("\ud800")).toBe(ValueHash("\ufffd"));

        // Default mode treats 2**60 as int (matches 2n**60n); bigint:true separates them
        a.expect(ValueHash(2 ** 60)).toBe(ValueHash(2n ** 60n));
        a.expect(ValueHash(2 ** 60, { bigint: true })).not.toBe(ValueHash(2n ** 60n, { bigint: true }));

        a.expect(() => ValueHash(1, null)).toThrow(TypeError);
        a.expect(() => ValueHash(1, { unknown: 1 })).toThrow(TypeError);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => ValueHash(1, x));
        verify.prototypeIntegrity(a, () => {
            ValueHash({ k: "v" });
        });
    });
});

// ============================================================================
// BSONEncode & BSONDecode
// ============================================================================
m.fn("BSONEncode", (t) => {
    t.it("encodes all BSON types, skips undefined props, maps array holes/undefined to null", (a) => {
        const oid = new ObjectId("507f1f77bcf86cd799439011");
        const ts = new Timestamp({ t: 1700000000, i: 7 });
        const dec = new Decimal128("123.450");
        const bin = new Binary(u8([1, 2, 3]), 4);
        const re = /abc/gimsu;
        const bre = new BSONRegExp("foo.*", "ix");
        const dt = new Date(1700000000000);
        const raw = u8([9, 8, 7]);
        const code = new Code("function() { return 1; }");
        const sparse = [1, undefined];
        sparse.length = 3;

        const doc = {
            i32: 42,
            dbl: -0,
            i64: 9007199254740993n,
            str: "hello\ud800",
            bool: true,
            nil: null,
            skip: undefined,
            dt,
            re,
            bre,
            raw,
            oid,
            ts,
            dec,
            bin,
            min: new MinKey(),
            max: new MaxKey(),
            code,
            arr: sparse,
        };

        const encoded = BSONEncode(doc);
        const out = BSONDecode(encoded);
        a.expect(out.i32).toBe(42);
        a.expect(Object.is(out.dbl, -0)).toBe(true);
        a.expect(out.i64).toBe(9007199254740993n);
        a.expect(out.str).toBe("hello\ufffd");
        a.expect(out.bool).toBe(true);
        a.expect(out.nil).toBe(null);
        a.expect("skip" in out).toBe(false);
        a.expect(out.dt).toBeInstanceOf(Date);
        a.expect(out.dt.getTime()).toBe(1700000000000);
        a.expect(out.re).toBeInstanceOf(RegExp);
        a.expect(out.re.source).toBe("abc");
        a.expect(out.re.flags).toBe("imsu");
        a.expect(out.bre).toBeInstanceOf(BSONRegExp);
        a.expect(out.bre.pattern).toBe("foo.*");
        a.expect(out.bre.options).toBe("ix");
        a.expect(out.raw).toBeInstanceOf(Uint8Array);
        a.expect(out.raw).toEqual(raw);
        a.expect(out.oid).toBeInstanceOf(ObjectId);
        a.expect(out.oid.toHexString()).toBe("507f1f77bcf86cd799439011");
        a.expect(out.ts).toBeInstanceOf(Timestamp);
        a.expect(out.ts.t).toBe(1700000000);
        a.expect(out.ts.i).toBe(7);
        a.expect(out.dec).toBeInstanceOf(Decimal128);
        a.expect(out.dec.toString()).toBe("123.450");
        a.expect(out.bin).toBeInstanceOf(Binary);
        a.expect(out.bin.subType).toBe(4);
        a.expect(out.bin.buffer).toEqual(u8([1, 2, 3]));
        a.expect(out.min).toBeInstanceOf(MinKey);
        a.expect(out.max).toBeInstanceOf(MaxKey);
        a.expect(out.code).toBeInstanceOf(Code);
        a.expect(out.code.code).toBe("function() { return 1; }");
        a.expect(out.arr).toEqual([1, null, null]);
    });

    t.it("rejects non-document top-level values, invalid Date, out-of-range BigInt, NUL keys, functions, symbols, and >200 depth", (a) => {
        verify.rejectsAll(a, (v) => BSONEncode(v), [
            null,
            undefined,
            42,
            "str",
            [1, 2],
            new Date(),
            /a/,
            u8([1, 2]),
            { d: new Date(NaN) },
            { big: 1n << 63n },
            { big: -(1n << 63n) - 1n },
            { "a\0b": 1 },
            { r: new RegExp("a\0b") },
            { f: () => {} },
            { s: Symbol("s") },
        ]);

        let deep = { leaf: 1 };
        for (let i = 0; i < 205; i++) deep = { n: deep };
        a.expect(() => BSONEncode(deep)).toThrow();
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => BSONEncode(x));
        verify.prototypeIntegrity(a, () => {
            BSONEncode({ a: 1, b: "two" });
        });
    });
});

m.fn("BSONDecode", (t) => {
    t.it("roundtrips generated BSON documents", (a) => {
        verify.roundtrip(a, {
            encode: (doc) => BSONEncode(doc),
            decode: (bytes) => BSONDecode(bytes),
            gen: bsonDocGen,
            trials: 60,
            seed: 3001,
            compare: sameValueOrStruct,
        });
    });

    t.it("rejects truncated, malformed, bad-UTF-8, bad-boolean, trailing-byte, DBPointer, code-with-scope, and >200 depth payloads", (a) => {
        // Minimal valid empty doc is 05 00 00 00 00
        verify.rejectsAll(a, (raw) => BSONDecode(raw), [
            u8([]),
            u8([0x04, 0x00, 0x00, 0x00]),
            // Wrong total length (claims 10, only 5 bytes)
            u8([0x0a, 0x00, 0x00, 0x00, 0x00]),
            // Missing trailing NUL terminator
            u8([0x05, 0x00, 0x00, 0x00, 0x01]),
            // Trailing extra byte after valid empty doc
            u8([0x05, 0x00, 0x00, 0x00, 0x00, 0x00]),
            // Invalid boolean byte 0x02
            u8([0x09, 0x00, 0x00, 0x00, 0x08, 0x62, 0x00, 0x02, 0x00]),
            // Invalid UTF-8 in key
            u8([0x09, 0x00, 0x00, 0x00, 0x08, 0xff, 0x00, 0x01, 0x00]),
            // Unknown type tag 0x55
            u8([0x08, 0x00, 0x00, 0x00, 0x55, 0x61, 0x00, 0x00]),
            // Deprecated DBPointer (0x0c)
            u8([0x1a, 0x00, 0x00, 0x00, 0x0c, 0x61, 0x00, 0x02, 0x00, 0x00, 0x00, 0x78, 0x00,
                0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0x00]),
            // Code with scope (0x0f)
            u8([0x19, 0x00, 0x00, 0x00, 0x0f, 0x61, 0x00, 0x10, 0x00, 0x00, 0x00,
                0x02, 0x00, 0x00, 0x00, 0x78, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00]),
        ], TypeError);
        // Nesting > 200 levels throws RangeError
        a.expect(() => BSONDecode(makeNestedBsonDoc(205))).toThrow(RangeError);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => BSONDecode(x));
        verify.prototypeIntegrity(a, () => {
            BSONDecode(BSONEncode({ ok: 1 }));
        });
    });
});

// ============================================================================
// BSON Helper Classes
// ============================================================================
m.cls("ObjectId", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs fresh id, copies from hex/bytes/ObjectId, and rejects invalid inputs", (a) => {
            const fresh1 = new ObjectId();
            const fresh2 = new ObjectId();
            a.expect(fresh1.toHexString()).toMatch(/^[0-9a-f]{24}$/);
            a.expect(fresh1.equals(fresh2)).toBe(false);

            const hex = "507f1f77bcf86cd799439011";
            const fromHex = new ObjectId(hex);
            const fromUpper = new ObjectId(hex.toUpperCase());
            const fromBytes = new ObjectId(fromHex.id);
            const fromCopy = new ObjectId(fromHex);
            a.expect(fromHex.toHexString()).toBe(hex);
            a.expect(fromUpper.toHexString()).toBe(hex);
            a.expect(fromBytes.toHexString()).toBe(hex);
            a.expect(fromCopy.toHexString()).toBe(hex);

            // id getter returns a copy
            const copy = fromHex.id;
            copy[0] ^= 0xff;
            a.expect(fromHex.toHexString()).toBe(hex);

            verify.rejectsAll(a, (x) => new ObjectId(x), [
                null,
                "short",
                "zzzzzzzzzzzzzzzzzzzzzzzz",
                u8([1, 2, 3]),
                12345,
                {},
            ], TypeError);
        });
    });

    c.fn("toHexString", (t) => {
        t.it("matches toString() and toJSON()", (a) => {
            const id = new ObjectId("0123456789abcdef01234567");
            a.expect(id.toHexString()).toBe("0123456789abcdef01234567");
            a.expect(id.toString()).toBe("0123456789abcdef01234567");
            a.expect(id.toJSON()).toBe("0123456789abcdef01234567");
            a.expect(JSON.stringify(id)).toBe("\"0123456789abcdef01234567\"");
        });
    });

    c.fn("equals", (t) => {
        t.it("compares against ObjectId and hex strings", (a) => {
            const id = new ObjectId("507f1f77bcf86cd799439011");
            a.expect(id.equals(new ObjectId("507f1f77bcf86cd799439011"))).toBe(true);
            a.expect(id.equals("507f1f77bcf86cd799439011")).toBe(true);
            a.expect(id.equals("507F1F77BCF86CD799439011")).toBe(true);
            a.expect(id.equals("000000000000000000000000")).toBe(false);
            a.expect(id.equals("not-an-oid")).toBe(false);
        });
    });

    c.fn("getTimestamp", (t) => {
        t.it("returns creation Date with second precision", (a) => {
            const id = ObjectId.createFromTime(1700000000);
            const dt = id.getTimestamp();
            a.expect(dt).toBeInstanceOf(Date);
            a.expect(dt.getTime()).toBe(1700000000 * 1000);
        });
    });

    c.fn("isValid", (t) => {
        t.it("validates candidates and returns false for absent/invalid values", (a) => {
            a.expect(ObjectId.isValid("507f1f77bcf86cd799439011")).toBe(true);
            a.expect(ObjectId.isValid(new Uint8Array(12))).toBe(true);
            a.expect(ObjectId.isValid(new ObjectId())).toBe(true);
            a.expect(ObjectId.isValid(undefined)).toBe(false);
            a.expect(ObjectId.isValid(null)).toBe(false);
            a.expect(ObjectId.isValid("1234")).toBe(false);
            a.expect(ObjectId.isValid(new Uint8Array(11))).toBe(false);
        });
    });

    c.fn("createFromTime", (t) => {
        t.it("sets the 4-byte timestamp prefix and zeroes the remaining 8 bytes", (a) => {
            const id = ObjectId.createFromTime(0x01020304);
            a.expect(id.toHexString()).toBe("010203040000000000000000");
        });
    });
});

m.cls("Timestamp", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs from { t, i } or BigInt, exposes t/i, toString(), and toJSON()", (a) => {
            const ts1 = new Timestamp({ t: 100, i: 5 });
            a.expect(ts1.t).toBe(100);
            a.expect(ts1.i).toBe(5);
            a.expect(ts1.toString()).toBe("Timestamp(100, 5)");
            a.expect(ts1.toJSON()).toEqual({ $timestamp: { t: 100, i: 5 } });

            const packed = (100n << 32n) | 5n;
            const ts2 = new Timestamp(packed);
            a.expect(ts2.t).toBe(100);
            a.expect(ts2.i).toBe(5);

            const tsZero = new Timestamp(0n);
            a.expect(tsZero.t).toBe(0);
            a.expect(tsZero.i).toBe(0);

            const tsMax = new Timestamp((1n << 64n) - 1n);
            a.expect(tsMax.t).toBe(0xffffffff);
            a.expect(tsMax.i).toBe(0xffffffff);

            a.expect(() => new Timestamp(-1n)).toThrow(RangeError);
            a.expect(() => new Timestamp(1n << 64n)).toThrow(RangeError);

            verify.rejectsAll(a, (x) => new Timestamp(x), [
                null,
                { t: -1, i: 0 },
                { t: 0, i: 0x100000000 },
                "bad",
            ]);
        });
    });
});

m.cls("Decimal128", (c) => {
    c.fn("constructor", (t) => {
        t.it("parses exact decimal128 strings, exposes toString/toJSON/toNumber, and rejects bad inputs", (a) => {
            const d = new Decimal128("123.450");
            a.expect(d.toString()).toBe("123.450");
            a.expect(d.toJSON()).toEqual({ $numberDecimal: "123.450" });
            a.expect(d.toNumber()).toBeCloseTo(123.45, 10);

            a.expect(new Decimal128("Infinity").toNumber()).toBe(Infinity);
            a.expect(new Decimal128("-Infinity").toNumber()).toBe(-Infinity);
            a.expect(Number.isNaN(new Decimal128("NaN").toNumber())).toBe(true);

            // More than 34 significant digits needing rounding -> RangeError
            a.expect(() => new Decimal128("12345678901234567890123456789012345")).toThrow(RangeError);
            // Exponent out of range -> RangeError
            a.expect(() => new Decimal128("1E7000")).toThrow(RangeError);
            a.expect(() => new Decimal128("1E-7000")).toThrow(RangeError);
            // Invalid syntax -> TypeError
            a.expect(() => new Decimal128("not-a-number")).toThrow(TypeError);
            verify.hostileArgs(a, (x) => new Decimal128(x));
        });
    });
});

m.cls("Binary", (c) => {
    c.fn("constructor", (t) => {
        t.it("copies bytes, validates subType 0..255, and exposes buffer/subType/length", (a) => {
            const src = u8([10, 20, 30]);
            const b = new Binary(src, 5);
            src[0] = 99;
            a.expect(b.subType).toBe(5);
            a.expect(b.length).toBe(3);
            a.expect(b.buffer).toEqual(u8([10, 20, 30]));

            const def = new Binary(u8([1]));
            a.expect(def.subType).toBe(0);

            a.expect(() => new Binary(u8([1]), -1)).toThrow();
            a.expect(() => new Binary(u8([1]), 256)).toThrow();
            verify.hostileArgs(a, (x) => new Binary(x));
        });
    });
});

m.cls("BSONRegExp", (c) => {
    c.fn("constructor", (t) => {
        t.it("stores pattern and options and rejects NUL bytes", (a) => {
            const r = new BSONRegExp("^abc$", "im");
            a.expect(r.pattern).toBe("^abc$");
            a.expect(r.options).toBe("im");

            const r2 = new BSONRegExp("xyz");
            a.expect(r2.options).toBe("");

            a.expect(() => new BSONRegExp("a\0b")).toThrow();
            a.expect(() => new BSONRegExp("a", "i\0")).toThrow();
        });
    });
});

m.cls("MinKey", (c) => {
    c.fn("toJSON", (t) => {
        t.it("returns { $minKey: 1 }", (a) => {
            a.expect(new MinKey().toJSON()).toEqual({ $minKey: 1 });
        });
    });
});

m.cls("MaxKey", (c) => {
    c.fn("toJSON", (t) => {
        t.it("returns { $maxKey: 1 }", (a) => {
            a.expect(new MaxKey().toJSON()).toEqual({ $maxKey: 1 });
        });
    });
});

m.cls("Code", (c) => {
    c.fn("constructor", (t) => {
        t.it("stores JS code string without evaluating it", (a) => {
            const c1 = new Code("throw new Error('never')");
            a.expect(c1.code).toBe("throw new Error('never')");
        });
    });
});

// ============================================================================
// structuredClone
// ============================================================================
m.fn("structuredClone", (t) => {
    t.it("clones primitives, special floats, BigInt, Date, RegExp, Map, Set, TypedArrays, DataView, Error, boxed primitives, cycles, and shared refs", (a) => {
        a.expect(Number.isNaN(serializeStructuredClone(NaN))).toBe(true);
        a.expect(serializeStructuredClone(Infinity)).toBe(Infinity);
        a.expect(serializeStructuredClone(-Infinity)).toBe(-Infinity);
        a.expect(Object.is(serializeStructuredClone(-0), -0)).toBe(true);
        a.expect(serializeStructuredClone(123456789012345678901234567890n)).toBe(123456789012345678901234567890n);

        const dt = new Date(1700000000123);
        const cdt = serializeStructuredClone(dt);
        a.expect(cdt).not.toBe(dt);
        a.expect(cdt.getTime()).toBe(dt.getTime());

        const re = /foo\d+/gi;
        const cre = serializeStructuredClone(re);
        a.expect(cre).not.toBe(re);
        a.expect(cre.source).toBe(re.source);
        a.expect(cre.flags).toBe(re.flags);

        const map = new Map([["a", 1], [{ k: 2 }, [3, 4]]]);
        const cmap = serializeStructuredClone(map);
        a.expect(cmap).not.toBe(map);
        a.expect(cmap.size).toBe(2);
        a.expect(cmap.get("a")).toBe(1);

        const set = new Set([1, "two", 3n]);
        const cset = serializeStructuredClone(set);
        a.expect(cset).not.toBe(set);
        a.expect([...cset]).toEqual([1, "two", 3n]);

        const views = [
            new Int8Array([-1, 0, 127]),
            new Uint8Array([0, 128, 255]),
            new Uint8ClampedArray([0, 255]),
            new Int16Array([-32768, 32767]),
            new Uint16Array([0, 65535]),
            new Int32Array([-1, 1]),
            new Uint32Array([0, 0xffffffff]),
            new Float32Array([1.5, -2.25]),
            new Float64Array([Math.PI, -Infinity]),
            new BigInt64Array([-1n, 1n << 62n]),
            new BigUint64Array([0n, (1n << 64n) - 1n]),
        ];
        for (const v of views) {
            const cv = serializeStructuredClone(v);
            a.expect(cv).not.toBe(v);
            a.expect(cv.constructor).toBe(v.constructor);
            a.expect(cv).toEqual(v);
        }

        const ab = new ArrayBuffer(8);
        const dv = new DataView(ab, 2, 4);
        dv.setUint32(0, 0x12345678, false);
        const cdv = serializeStructuredClone(dv);
        a.expect(cdv).toBeInstanceOf(DataView);
        a.expect(cdv.byteLength).toBe(4);
        a.expect(cdv.getUint32(0, false)).toBe(0x12345678);

        // Error and boxed primitives
        const err = new TypeError("boom");
        const cerr = serializeStructuredClone(err);
        a.expect(cerr).toBeInstanceOf(TypeError);
        a.expect(cerr.message).toBe("boom");
        a.expect(serializeStructuredClone(new Number(7)).valueOf()).toBe(7);
        a.expect(serializeStructuredClone(new String("hi")).valueOf()).toBe("hi");
        a.expect(serializeStructuredClone(new Boolean(true)).valueOf()).toBe(true);

        // Cycles and shared references
        const shared = { v: 1 };
        const cyc = { x: shared, y: shared };
        cyc.self = cyc;
        const ccyc = serializeStructuredClone(cyc);
        a.expect(ccyc).not.toBe(cyc);
        a.expect(ccyc.self).toBe(ccyc);
        a.expect(ccyc.x).toBe(ccyc.y);
        a.expect(ccyc.x).not.toBe(shared);

        // Getter materialized as data property
        const withGetter = {};
        Object.defineProperty(withGetter, "val", { enumerable: true, get: () => 99 });
        const clonedGetter = serializeStructuredClone(withGetter);
        a.expect(clonedGetter.val).toBe(99);
        a.expect(Object.getOwnPropertyDescriptor(clonedGetter, "val").value).toBe(99);
    });

    t.it("supports options.transfer and rejects duplicate, detached, non-transferable, and unclonable values", (a) => {
        const ab = new ArrayBuffer(16);
        new Uint8Array(ab).set([1, 2, 3, 4]);
        const cloned = serializeStructuredClone({ buf: ab }, { transfer: [ab] });
        a.expect(ab.byteLength).toBe(0);
        a.expect(cloned.buf.byteLength).toBe(16);
        a.expect(new Uint8Array(cloned.buf).subarray(0, 4)).toEqual(u8([1, 2, 3, 4]));

        // Detached buffer cannot be cloned or transferred again
        a.expect(() => serializeStructuredClone(ab)).toThrow();
        a.expect(() => serializeStructuredClone({}, { transfer: [ab] })).toThrow();

        // Duplicate transfer entry
        const ab2 = new ArrayBuffer(4);
        a.expect(() => serializeStructuredClone(ab2, { transfer: [ab2, ab2] })).toThrow();

        // Non-transferable entry
        a.expect(() => serializeStructuredClone({}, { transfer: [{}] })).toThrow();

        // Non-object options -> TypeError
        a.expect(() => serializeStructuredClone(1, "bad")).toThrow(TypeError);

        // Unclonable values: function, symbol, Proxy
        verify.rejectsAll(a, (v) => serializeStructuredClone(v), [
            () => {},
            Symbol("s"),
            new Proxy({}, {}),
        ]);
    });

    t.it("roundtrips gen.json() cleanly and preserves prototype integrity", (a) => {
        verify.roundtrip(a, {
            encode: (v) => serializeStructuredClone(v),
            decode: (v) => v,
            gen: gen.json({ maxDepth: 3 }),
            trials: 80,
            seed: 4001,
            compare: jsonLikeNoNegZero,
        });
        verify.prototypeIntegrity(a, () => {
            serializeStructuredClone({ a: [1, 2], m: new Map([["k", "v"]]) });
        });
    });
});

m.run();

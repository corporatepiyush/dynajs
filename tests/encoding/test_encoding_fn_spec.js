// covers: contract dyna:encoding.* -- function-level spec for dyna:encoding codecs, varints, JSON5, StableStringify, JSONPath, QR, and charset detection
import {
    HexEncode,
    hexEncodeInto,
    HexDecode,
    hexDecodeInto,
    Base64Encode,
    base64EncodeInto,
    Base64Decode,
    base64DecodeInto,
    Base64URLEncode,
    base64UrlEncodeInto,
    Base64URLDecode,
    base64UrlDecodeInto,
    Base32Encode,
    base32EncodeInto,
    Base32Decode,
    base32DecodeInto,
    Base32HexEncode,
    base32HexEncodeInto,
    Base32HexDecode,
    base32HexDecodeInto,
    Base85Encode,
    base85EncodeInto,
    Base85Decode,
    base85DecodeInto,
    Base58Encode,
    base58EncodeInto,
    Base58Decode,
    base58DecodeInto,
    Base58CheckEncode,
    base58CheckEncodeInto,
    Base58CheckDecode,
    base58CheckDecodeInto,
    BaseXEncode,
    BaseXDecode,
    PutUvarint,
    PutVarint,
    Uvarint,
    Varint,
    appendUvarint,
    uvarintAt,
    varintAt,
    DetectEncoding,
    detectEncoding,
    JSON5Parse,
    JSON5Stringify,
    StableStringify,
    JSONPath,
    QREncode,
    QRToString,
} from "dyna:encoding";
import { describeModule, gen, match, verify } from "dyna:test";

const m = describeModule("dyna:encoding");
const u8 = (arr) => new Uint8Array(arr);
const dec = new TextDecoder();
const enc = new TextEncoder();

// ============================================================================
// Hex
// ============================================================================
m.fn("HexEncode", (t) => {
    t.param("RFC 4648 hex vectors", [
        { raw: u8([]), want: "" },
        { raw: enc.encode("f"), want: "66" },
        { raw: enc.encode("fo"), want: "666f" },
        { raw: enc.encode("foobar"), want: "666f6f626172" },
        { raw: u8([0x00, 0x0f, 0xa5, 0xff]), want: "000fa5ff" },
    ], (a, row) => {
        a.expect(HexEncode(row.raw)).toBe(row.want);
    });

    t.property("roundtrips with HexDecode", { seed: 301, trials: 100 },
        [gen.bytes({ min: 0, max: 96 })],
        (a, raw) => {
            const h = HexEncode(raw);
            a.eq(h.length, raw.length * 2);
            a.deep(HexDecode(h), raw);
            a.deep(HexDecode(h.toUpperCase()), raw);
        }
    );

    t.it("rejects hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => HexEncode(x));
    });
});

m.fn("hexEncodeInto", (t) => {
    t.it("writes lowercase hex into caller buffer, rejects undersized and overlapping", (a) => {
        const src = u8([0xde, 0xad, 0xbe, 0xef]);
        const out = new Uint8Array(8);
        a.expect(hexEncodeInto(src, out)).toBe(8);
        a.expect(dec.decode(out)).toBe("deadbeef");

        // Undersized throws RangeError and writes nothing
        const small = u8([0xaa, 0xbb, 0xcc]);
        a.expect(() => hexEncodeInto(src, small)).toThrow(RangeError);
        a.expect(small).toEqual(u8([0xaa, 0xbb, 0xcc]));

        // Overlapping buffer refused
        const shared = new Uint8Array(16);
        shared.set(src, 0);
        a.expect(() => hexEncodeInto(shared.subarray(0, 4), shared.subarray(2, 10))).toThrow();
    });
});

m.fn("HexDecode", (t) => {
    t.it("throws SyntaxError on odd length or invalid hex digit", (a) => {
        a.expect(() => HexDecode("a")).toThrow(SyntaxError);
        a.expect(() => HexDecode("zz")).toThrow(SyntaxError);
        a.expect(() => HexDecode("0g")).toThrow(SyntaxError);
    });

    t.it("rejects hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => HexDecode(x));
    });
});

m.fn("hexDecodeInto", (t) => {
    t.it("decodes into caller buffer and enforces capacity", (a) => {
        const out = new Uint8Array(4);
        a.expect(hexDecodeInto("DEadBEef", out)).toBe(4);
        a.expect(out).toEqual(u8([0xde, 0xad, 0xbe, 0xef]));
        a.expect(() => hexDecodeInto("deadbeef", new Uint8Array(3))).toThrow(RangeError);
        a.expect(() => hexDecodeInto("abc", new Uint8Array(4))).toThrow(SyntaxError);
    });
});

// ============================================================================
// Base64
// ============================================================================
m.fn("Base64Encode", (t) => {
    t.param("RFC 4648 base64 vectors", [
        { raw: "", want: "" },
        { raw: "f", want: "Zg==" },
        { raw: "fo", want: "Zm8=" },
        { raw: "foo", want: "Zm9v" },
        { raw: "foob", want: "Zm9vYg==" },
        { raw: "fooba", want: "Zm9vYmE=" },
        { raw: "foobar", want: "Zm9vYmFy" },
        { raw: "é", want: "w6k=" },
    ], (a, row) => {
        a.expect(Base64Encode(row.raw)).toBe(row.want);
    });

    t.property("roundtrips with Base64Decode", { seed: 302, trials: 100 },
        [gen.bytes({ min: 0, max: 96 })],
        (a, raw) => {
            a.deep(Base64Decode(Base64Encode(raw)), raw);
        }
    );
});

m.fn("base64EncodeInto", (t) => {
    t.it("writes padded base64 into caller buffer and checks capacity", (a) => {
        const src = enc.encode("foobar");
        const out = new Uint8Array(8);
        a.expect(base64EncodeInto(src, out)).toBe(8);
        a.expect(dec.decode(out)).toBe("Zm9vYmFy");
        a.expect(() => base64EncodeInto(src, new Uint8Array(7))).toThrow(RangeError);
    });
});

m.fn("Base64Decode", (t) => {
    t.it("rejects malformed base64 and hostile args", (a) => {
        a.expect(() => Base64Decode("!!!")).toThrow(SyntaxError);
        a.expect(() => Base64Decode("abcde")).toThrow(SyntaxError);
        verify.hostileArgs(a, (x) => Base64Decode(x));
    });
});

m.fn("base64DecodeInto", (t) => {
    t.it("decodes into caller buffer and enforces capacity", (a) => {
        const out = new Uint8Array(6);
        a.expect(base64DecodeInto("Zm9vYmFy", out)).toBe(6);
        a.expect(dec.decode(out)).toBe("foobar");
        a.expect(() => base64DecodeInto("Zm9vYmFy", new Uint8Array(5))).toThrow(RangeError);
    });
});

// ============================================================================
// Base64URL
// ============================================================================
m.fn("Base64URLEncode", (t) => {
    t.it("uses -_ without padding and roundtrips", (a) => {
        const raw = u8([0xfb, 0xff, 0xbf]);
        const s = Base64URLEncode(raw);
        a.expect(s).toBe("-_-_");
        a.expect(Base64URLEncode(u8([0xfb]))).toBe("-w");
    });

    t.property("roundtrips with Base64URLDecode", { seed: 303, trials: 100 },
        [gen.bytes({ min: 0, max: 96 })],
        (a, raw) => {
            const s = Base64URLEncode(raw);
            a.ok(!s.includes("=") && !s.includes("+") && !s.includes("/"));
            a.deep(Base64URLDecode(s), raw);
        }
    );
});

m.fn("base64UrlEncodeInto", (t) => {
    t.it("encodes unpadded base64url into caller buffer", (a) => {
        const src = u8([0xfb, 0xff, 0xbf, 0x01]);
        const out = new Uint8Array(8);
        const n = base64UrlEncodeInto(src, out);
        a.expect(dec.decode(out.subarray(0, n))).toBe(Base64URLEncode(src));
        a.expect(() => base64UrlEncodeInto(src, new Uint8Array(7))).toThrow(RangeError);
    });
});

m.fn("Base64URLDecode", (t) => {
    t.it("rejects 4k+1 lengths and stray +/ characters", (a) => {
        a.expect(() => Base64URLDecode("a")).toThrow(SyntaxError);
        a.expect(() => Base64URLDecode("abcde")).toThrow(SyntaxError);
        a.expect(() => Base64URLDecode("ab+c")).toThrow(SyntaxError);
        a.expect(() => Base64URLDecode("ab/c")).toThrow(SyntaxError);
    });
});

m.fn("base64UrlDecodeInto", (t) => {
    t.it("decodes unpadded base64url into caller buffer", (a) => {
        const out = new Uint8Array(6);
        const n = base64UrlDecodeInto("Zm9vYmFy", out);
        a.expect(n).toBe(6);
        a.expect(dec.decode(out.subarray(0, n))).toBe("foobar");
        a.expect(() => base64UrlDecodeInto("Zm9vYmFy", new Uint8Array(5))).toThrow(RangeError);
    });
});

// ============================================================================
// Base32 & Base32Hex
// ============================================================================
m.fn("Base32Encode", (t) => {
    t.param("RFC 4648 base32 vectors", [
        { raw: "", want: "" },
        { raw: "f", want: "MY======" },
        { raw: "fo", want: "MZXQ====" },
        { raw: "foo", want: "MZXW6===" },
        { raw: "foob", want: "MZXW6YQ=" },
        { raw: "fooba", want: "MZXW6YTB" },
        { raw: "foobar", want: "MZXW6YTBOI======" },
    ], (a, row) => {
        a.expect(Base32Encode(row.raw)).toBe(row.want);
    });

    t.property("roundtrips with Base32Decode", { seed: 304, trials: 80 },
        [gen.bytes({ min: 0, max: 80 })],
        (a, raw) => {
            a.deep(Base32Decode(Base32Encode(raw)), raw);
        }
    );
});

m.fn("base32EncodeInto", (t) => {
    t.it("encodes base32 into caller buffer and enforces capacity", (a) => {
        const src = enc.encode("fooba");
        const out = new Uint8Array(8);
        a.expect(base32EncodeInto(src, out)).toBe(8);
        a.expect(dec.decode(out)).toBe("MZXW6YTB");
        a.expect(() => base32EncodeInto(src, new Uint8Array(7))).toThrow(RangeError);
    });
});

m.fn("Base32Decode", (t) => {
    t.it("rejects invalid base32 characters and padding", (a) => {
        a.expect(() => Base32Decode("1890====")).toThrow(SyntaxError);
        verify.hostileArgs(a, (x) => Base32Decode(x));
    });
});

m.fn("base32DecodeInto", (t) => {
    t.it("decodes padded base32 into caller buffer", (a) => {
        const out = new Uint8Array(5);
        a.expect(base32DecodeInto("MZXW6YTB", out)).toBe(5);
        a.expect(dec.decode(out)).toBe("fooba");
        a.expect(() => base32DecodeInto("MZXW6YTB", new Uint8Array(4))).toThrow(RangeError);
    });
});

m.fn("Base32HexEncode", (t) => {
    t.param("RFC 4648 base32hex vectors", [
        { raw: "", want: "" },
        { raw: "f", want: "CO======" },
        { raw: "fo", want: "CPNG====" },
        { raw: "foo", want: "CPNMU===" },
        { raw: "foobar", want: "CPNMUOJ1E8======" },
    ], (a, row) => {
        a.expect(Base32HexEncode(row.raw)).toBe(row.want);
    });

    t.property("roundtrips with Base32HexDecode", { seed: 305, trials: 80 },
        [gen.bytes({ min: 0, max: 80 })],
        (a, raw) => {
            a.deep(Base32HexDecode(Base32HexEncode(raw)), raw);
        }
    );
});

m.fn("base32HexEncodeInto", (t) => {
    t.it("encodes base32hex into caller buffer", (a) => {
        const src = enc.encode("foo");
        const out = new Uint8Array(8);
        a.expect(base32HexEncodeInto(src, out)).toBe(8);
        a.expect(dec.decode(out)).toBe("CPNMU===");
        a.expect(() => base32HexEncodeInto(src, new Uint8Array(7))).toThrow(RangeError);
    });
});

m.fn("Base32HexDecode", (t) => {
    t.it("rejects characters outside extended hex alphabet", (a) => {
        a.expect(() => Base32HexDecode("WWWWWWWW")).toThrow(SyntaxError);
    });
});

m.fn("base32HexDecodeInto", (t) => {
    t.it("decodes base32hex into caller buffer", (a) => {
        const out = new Uint8Array(5);
        const n = base32HexDecodeInto("CPNMU===", out);
        a.expect(n).toBe(3);
        a.expect(dec.decode(out.subarray(0, n))).toBe("foo");
    });
});

// ============================================================================
// Base85 (Ascii85)
// ============================================================================
m.fn("Base85Encode", (t) => {
    t.it("matches Adobe Ascii85 known vectors including z shorthand", (a) => {
        a.expect(Base85Encode(u8([0, 0, 0, 0]))).toBe("z");
        a.expect(Base85Encode(u8([]))).toBe("");
        a.expect(Base85Encode(enc.encode("Man "))).toBe("9jqo^");
    });

    t.property("roundtrips with Base85Decode", { seed: 306, trials: 80 },
        [gen.bytes({ min: 0, max: 80 })],
        (a, raw) => {
            a.deep(Base85Decode(Base85Encode(raw)), raw);
        }
    );
});

m.fn("base85EncodeInto", (t) => {
    t.it("writes ascii85 into caller buffer and checks capacity", (a) => {
        const src = u8([0, 0, 0, 0, 1, 2, 3, 4]);
        const out = new Uint8Array(10);
        const n = base85EncodeInto(src, out);
        a.expect(dec.decode(out.subarray(0, n))).toBe(Base85Encode(src));
        a.expect(() => base85EncodeInto(src, new Uint8Array(9))).toThrow(RangeError);
    });
});

m.fn("Base85Decode", (t) => {
    t.it("skips ASCII whitespace and rejects invalid ascii85", (a) => {
        const encoded = Base85Encode(enc.encode("Hello World!"));
        const wrapped = " \t\n" + encoded.slice(0, 5) + "\r\n" + encoded.slice(5) + " ";
        a.expect(dec.decode(Base85Decode(wrapped))).toBe("Hello World!");
        a.expect(() => Base85Decode("~invalid~")).toThrow(SyntaxError);
    });
});

m.fn("base85DecodeInto", (t) => {
    t.it("decodes ascii85 into caller buffer", (a) => {
        const txt = Base85Encode(u8([0, 0, 0, 0, 9, 8]));
        const out = new Uint8Array(4 * txt.length);
        const n = base85DecodeInto(txt, out);
        a.expect(out.subarray(0, n)).toEqual(u8([0, 0, 0, 0, 9, 8]));
        a.expect(() => base85DecodeInto(txt, new Uint8Array(4 * txt.length - 1))).toThrow(RangeError);
    });
});

// ============================================================================
// Base58, Base58Check, BaseX
// ============================================================================
m.fn("Base58Encode", (t) => {
    t.it("maps leading zero bytes to leading 1s", (a) => {
        a.expect(Base58Encode(u8([0, 0, 0]))).toBe("111");
        a.expect(Base58Encode(enc.encode("Hello World"))).toBe("JxF12TrwUP45BMd");
    });

    t.property("roundtrips with Base58Decode", { seed: 307, trials: 60 },
        [gen.bytes({ min: 0, max: 64 })],
        (a, raw) => {
            a.deep(Base58Decode(Base58Encode(raw)), raw);
        }
    );
});

m.fn("base58EncodeInto", (t) => {
    t.it("encodes into caller buffer and refuses inputs over 4096 bytes", (a) => {
        const src = enc.encode("Hello World");
        const out = new Uint8Array(Math.floor((src.length * 8) / 5) + 1);
        const n = base58EncodeInto(src, out);
        a.expect(dec.decode(out.subarray(0, n))).toBe("JxF12TrwUP45BMd");

        const big = new Uint8Array(4097);
        a.expect(() => base58EncodeInto(big, new Uint8Array(8000))).toThrow(RangeError);
    });
});

m.fn("Base58Decode", (t) => {
    t.it("rejects characters outside Bitcoin base58 alphabet (0, O, I, l)", (a) => {
        a.expect(() => Base58Decode("0")).toThrow(SyntaxError);
        a.expect(() => Base58Decode("O")).toThrow(SyntaxError);
        a.expect(() => Base58Decode("I")).toThrow(SyntaxError);
        a.expect(() => Base58Decode("l")).toThrow(SyntaxError);
    });
});

m.fn("base58DecodeInto", (t) => {
    t.it("decodes into caller buffer and enforces capacity", (a) => {
        const txt = "JxF12TrwUP45BMd";
        const out = new Uint8Array(txt.length);
        const n = base58DecodeInto(txt, out);
        a.expect(dec.decode(out.subarray(0, n))).toBe("Hello World");
        a.expect(() => base58DecodeInto(txt, new Uint8Array(txt.length - 1))).toThrow(RangeError);
    });
});

m.fn("Base58CheckEncode", (t) => {
    t.it("matches known Bitcoin Base58Check vector", (a) => {
        a.expect(Base58CheckEncode(new Uint8Array(21))).toBe("1111111111111111111114oLvT2");
    });

    t.property("roundtrips with Base58CheckDecode", { seed: 308, trials: 60 },
        [gen.bytes({ min: 0, max: 64 })],
        (a, raw) => {
            const s = Base58CheckEncode(raw);
            a.deep(Base58CheckDecode(s), raw);
        }
    );
});

m.fn("base58CheckEncodeInto", (t) => {
    t.it("encodes base58check into caller buffer", (a) => {
        const src = u8([0, 1, 2, 3, 4, 5]);
        const cap = Math.floor(((src.length + 4) * 8) / 5) + 1;
        const out = new Uint8Array(cap);
        const n = base58CheckEncodeInto(src, out);
        a.expect(dec.decode(out.subarray(0, n))).toBe(Base58CheckEncode(src));
        a.expect(() => base58CheckEncodeInto(src, new Uint8Array(cap - 1))).toThrow(RangeError);
    });
});

m.fn("Base58CheckDecode", (t) => {
    t.it("throws SyntaxError on checksum mismatch or too-short input", (a) => {
        const good = Base58CheckEncode(u8([1, 2, 3, 4]));
        const last = good[good.length - 1];
        const bad = good.slice(0, -1) + (last === "1" ? "2" : "1");
        a.expect(() => Base58CheckDecode(bad)).toThrow(SyntaxError);
        a.expect(() => Base58CheckDecode("11")).toThrow(SyntaxError);
    });
});

m.fn("base58CheckDecodeInto", (t) => {
    t.it("decodes base58check into caller buffer", (a) => {
        const src = u8([0, 42, 99, 255]);
        const txt = Base58CheckEncode(src);
        const out = new Uint8Array(txt.length);
        const n = base58CheckDecodeInto(txt, out);
        a.expect(out.subarray(0, n)).toEqual(src);
    });
});

m.fn("BaseXEncode", (t) => {
    t.property("roundtrips with BaseXDecode over custom alphabets", { seed: 309, trials: 50 },
        [gen.bytes({ min: 0, max: 40 })],
        (a, raw) => {
            const alpha16 = "0123456789abcdef";
            a.deep(BaseXDecode(BaseXEncode(raw, alpha16), alpha16), raw);
            const alpha2 = "01";
            a.deep(BaseXDecode(BaseXEncode(raw, alpha2), alpha2), raw);
        }
    );

    t.it("rejects invalid alphabets (< 2 chars or duplicates)", (a) => {
        a.expect(() => BaseXEncode(u8([1]), "a")).toThrow();
        a.expect(() => BaseXEncode(u8([1]), "aab")).toThrow();
    });
});

m.fn("BaseXDecode", (t) => {
    t.it("rejects characters not in custom alphabet", (a) => {
        a.expect(() => BaseXDecode("2", "01")).toThrow(SyntaxError);
    });
});

// ============================================================================
// Varints (LEB128 unsigned & zigzag signed)
// ============================================================================
m.fn("PutUvarint", (t) => {
    t.it("roundtrips boundaries from 0 up to 2^64-1", (a) => {
        verify.boundaries(a, [
            0, 1, 127, 128, 16383, 16384,
            Number.MAX_SAFE_INTEGER,
            (1n << 53n),
            (1n << 63n),
            (1n << 64n) - 1n,
        ], (v) => {
            const buf = PutUvarint(v);
            const [got, n] = Uvarint(buf);
            a.expect(n).toBe(buf.length);
            a.expect(got).toBe(v);
        });
        a.expect(() => PutUvarint(-1)).toThrow(RangeError);
    });

    t.property("roundtrips random non-negative integers", { seed: 310, trials: 100 },
        [gen.int(0, 0x7fffffff)],
        (a, v) => {
            const buf = PutUvarint(v);
            const [got, n] = Uvarint(buf);
            a.eq(got, v);
            a.eq(n, buf.length);
        }
    );
});

m.fn("Uvarint", (t) => {
    t.it("handles truncated buffers and 64-bit overflow", (a) => {
        const [v0, n0] = Uvarint(u8([]));
        a.expect(v0).toBe(0);
        a.expect(n0).toBe(0);
        const [v1, n1] = Uvarint(u8([0x80]));
        a.expect(v1).toBe(0);
        a.expect(n1).toBe(0);
        // 11 continuation bytes -> 64-bit overflow throws RangeError
        a.expect(() => Uvarint(u8([0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01]))).toThrow(RangeError);
    });
});

m.fn("PutVarint", (t) => {
    t.it("roundtrips signed boundaries from -2^63 to 2^63-1", (a) => {
        verify.boundaries(a, [
            0, -1, 1, -2, 2, -64, 63, -65, 64,
            Number.MIN_SAFE_INTEGER,
            Number.MAX_SAFE_INTEGER,
            -(1n << 63n),
            (1n << 63n) - 1n,
        ], (v) => {
            const buf = PutVarint(v);
            const [got, n] = Varint(buf);
            a.expect(n).toBe(buf.length);
            a.expect(got).toBe(v);
        });
    });

    t.property("roundtrips random signed integers", { seed: 311, trials: 100 },
        [gen.int(-0x3fffffff, 0x3fffffff)],
        (a, v) => {
            const buf = PutVarint(v);
            const [got, n] = Varint(buf);
            a.eq(got, v);
            a.eq(n, buf.length);
        }
    );
});

m.fn("Varint", (t) => {
    t.it("uses zigzag encoding (0->0, -1->1, 1->2, -2->3)", (a) => {
        a.expect(PutVarint(0)).toEqual(u8([0]));
        a.expect(PutVarint(-1)).toEqual(u8([1]));
        a.expect(PutVarint(1)).toEqual(u8([2]));
        a.expect(PutVarint(-2)).toEqual(u8([3]));
        a.expect(Varint(u8([3]))).toEqual([-2, 1]);
    });
});

m.fn("appendUvarint", (t) => {
    t.it("writes at offset and returns new end offset; refuses undersized without partial write", (a) => {
        const buf = new Uint8Array(16);
        const off1 = appendUvarint(buf, 300, 0);
        const off2 = appendUvarint(buf, 127, off1);
        a.expect(uvarintAt(buf, 0)).toBe(300);
        a.expect(uvarintAt(buf, off1)).toBe(127);
        a.expect(off2).toBe(off1 + 1);

        const tiny = u8([0xaa]);
        a.expect(() => appendUvarint(tiny, 300, 0)).toThrow(RangeError);
        a.expect(tiny[0]).toBe(0xaa);
    });
});

m.fn("uvarintAt", (t) => {
    t.it("reads uvarint at offset, returns 0 on truncated, throws RangeError on 64-bit overflow", (a) => {
        const buf = new Uint8Array(20);
        const off1 = appendUvarint(buf, (1n << 60n) + 7n, 2);
        a.expect(uvarintAt(buf, 2)).toBe((1n << 60n) + 7n);
        a.expect(uvarintAt(u8([0x80]), 0)).toBe(0);
        const ov = u8([0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01]);
        a.expect(() => uvarintAt(ov, 0)).toThrow(RangeError);
        a.expect(off1).toBeGreaterThan(2);
    });
});

m.fn("varintAt", (t) => {
    t.it("reads signed zigzag varint at offset", (a) => {
        const b1 = PutVarint(-123456);
        const padded = new Uint8Array(b1.length + 3);
        padded.set(b1, 3);
        a.expect(varintAt(padded, 3)).toBe(-123456);
    });
});

// ============================================================================
// DetectEncoding / detectEncoding
// ============================================================================
m.fn("DetectEncoding", (t) => {
    t.it("detects UTF-8, BOMs, and enforces allowList", (a) => {
        a.expect(DetectEncoding(enc.encode("hello world"))).toMatch(/utf-8|ascii/i);
        a.expect(DetectEncoding(u8([0xef, 0xbb, 0xbf, 0x61]))).toMatch(/utf-8/i);
        a.expect(DetectEncoding(u8([0xff, 0xfe, 0x41, 0x00]))).toMatch(/utf-16le/i);
        a.expect(DetectEncoding(u8([0xfe, 0xff, 0x00, 0x41]))).toMatch(/utf-16be/i);
        a.expect(() => DetectEncoding(u8([0xef, 0xbb, 0xbf, 0x61]), { allowList: ["latin1"] })).toThrow(TypeError);
    });

    t.it("rejects hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => DetectEncoding(x));
    });
});

m.fn("detectEncoding", (t) => {
    t.it("matches DetectEncoding alias", (a) => {
        const sample = enc.encode("café naïve résumé");
        a.expect(detectEncoding(sample)).toBe(DetectEncoding(sample));
    });
});

// ============================================================================
// JSON5Parse, JSON5Stringify, StableStringify
// ============================================================================
m.fn("JSON5Parse", (t) => {
    t.it("parses JSON5 extensions and enforces depth cap 256", (a) => {
        const doc = `{
            // line comment
            unquoted: 'single',
            hex: 0x10,
            trailing: [1, 2, 3,],
            /* block comment */
            nanVal: NaN,
            infVal: Infinity,
        }`;
        const parsed = JSON5Parse(doc);
        a.expect(parsed).toMatchObject({
            unquoted: "single",
            hex: 16,
            trailing: [1, 2, 3],
            infVal: Infinity,
        });
        a.expect(parsed.nanVal).toBeNaN();

        const tooDeep = "[".repeat(260) + "]".repeat(260);
        a.expect(() => JSON5Parse(tooDeep)).toThrow(RangeError);
    });

    t.it("rejects hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => JSON5Parse(x));
    });
});

m.fn("JSON5Stringify", (t) => {
    t.property("roundtrips JSON-compatible values with JSON5Parse", { seed: 312, trials: 60 },
        [gen.record({
            id: gen.int(-1000, 1000),
            name: gen.utf8({ min: 0, max: 20 }),
            flag: gen.bool(),
            nums: gen.array(gen.int(-50, 50), { min: 0, max: 6 }),
        })],
        (a, obj) => {
            const s = JSON5Stringify(obj);
            a.deep(JSON5Parse(s), obj);
        }
    );

    t.it("clamps indent to 0..10 and supports NaN/Infinity", (a) => {
        const s = JSON5Stringify({ a: NaN, b: Infinity, c: -Infinity }, { indent: 2.9 });
        a.expect(s).toContain("NaN");
        a.expect(s).toContain("Infinity");
        const parsed = JSON5Parse(s);
        a.expect(parsed.a).toBeNaN();
        a.expect(parsed.b).toBe(Infinity);
        a.expect(parsed.c).toBe(-Infinity);
    });
});

m.fn("StableStringify", (t) => {
    t.it("produces RFC 8785 canonical key order and rejects NaN/Infinity", (a) => {
        const a1 = StableStringify({ z: 1, a: 2, m: { b: true, a: false } });
        const a2 = StableStringify({ m: { a: false, b: true }, a: 2, z: 1 }, { indent: 4 });
        a.expect(a1).toBe('{"a":2,"m":{"a":false,"b":true},"z":1}');
        a.expect(a2).toBe(a1);
        a.expect(() => StableStringify({ x: NaN })).toThrow();
        a.expect(() => StableStringify({ x: Infinity })).toThrow();
    });

    t.property("roundtrips with JSON.parse and is invariant to key insertion order", { seed: 313, trials: 60 },
        [gen.record({
            k1: gen.int(-500, 500),
            k2: gen.ascii({ min: 0, max: 16 }),
            k3: gen.bool(),
        })],
        (a, obj) => {
            const rev = { k3: obj.k3, k2: obj.k2, k1: obj.k1 };
            const s1 = StableStringify(obj);
            const s2 = StableStringify(rev);
            a.eq(s1, s2);
            a.deep(JSON.parse(s1), obj);
        }
    );
});

// ============================================================================
// Class JSONPath
// ============================================================================
m.cls("JSONPath", (c) => {
    const sample = {
        store: {
            book: [
                { author: "Alice", price: 8.95 },
                { author: "Bob", price: 12.99 },
                { author: "Carol", price: 5.5 },
            ],
            bicycle: { color: "red", price: 19.95 },
        },
    };

    c.fn("constructor", (t) => {
        t.it("compiles valid RFC 9535 expressions and rejects invalid or > 4096 bytes", (a) => {
            const jp = new JSONPath("$.store.book[*].author");
            a.expect(jp).toBeInstanceOf(JSONPath);
            a.expect(() => new JSONPath("$$$invalid[[")).toThrow();
            a.expect(() => new JSONPath("$." + "a".repeat(4100))).toThrow();
        });

        t.it("rejects hostile arguments", (a) => {
            verify.hostileArgs(a, (x) => new JSONPath(x));
        });
    });

    c.fn("all", (t) => {
        t.it("evaluates wildcards, recursive descent, slices, and filters", (a) => {
            a.expect(new JSONPath("$.store.book[*].author").all(sample)).toEqual(["Alice", "Bob", "Carol"]);
            a.expect(new JSONPath("$..price").all(sample)).toEqual([8.95, 12.99, 5.5, 19.95]);
            a.expect(new JSONPath("$.store.book[?@.price < 10].author").all(sample)).toEqual(["Alice", "Carol"]);
            a.expect(new JSONPath("$.store.book[0:2].author").all(sample)).toEqual(["Alice", "Bob"]);
            a.expect(new JSONPath("$.nonexistent").all(sample)).toEqual([]);
        });
    });

    c.fn("first", (t) => {
        t.it("returns first match or undefined when absent", (a) => {
            a.expect(new JSONPath("$.store.book[*].author").first(sample)).toBe("Alice");
            a.expect(new JSONPath("$.store.book[?@.price > 100]").first(sample)).toBeUndefined();
        });
    });

    c.fn("paths", (t) => {
        t.it("returns normalized RFC 9535 path strings", (a) => {
            const p = new JSONPath("$.store.book[?@.price < 10].author").paths(sample);
            a.expect(p).toEqual([
                "$['store']['book'][0]['author']",
                "$['store']['book'][2]['author']",
            ]);
        });
    });
});

// ============================================================================
// QREncode & QRToString
// ============================================================================
m.fn("QREncode", (t) => {
    t.it("encodes text across ecc levels and validates version/mask bounds", (a) => {
        verify.prototypeIntegrity(a, () => {
            for (const ecc of ["L", "M", "Q", "H"]) {
                const qr = QREncode("https://dynajs.dev", { ecc });
                a.expect(qr).toMatchObject({
                    version: match.predicate((v) => Number.isInteger(v) && v >= 1 && v <= 40, "version 1..40"),
                    size: match.any(Number),
                });
                a.expect(qr.size).toBe(qr.version * 4 + 17);
                a.expect(qr.modules).toBeInstanceOf(Uint8Array);
                a.expect(qr.modules.length).toBe(qr.size * qr.size);
            }
            const fixed = QREncode("hi", { version: 2, mask: 3, ecc: "M" });
            a.expect(fixed.version).toBe(2);
            a.expect(fixed.size).toBe(25);
        });
        a.expect(() => QREncode("hi", { version: 0 })).toThrow(RangeError);
        a.expect(() => QREncode("hi", { version: 41 })).toThrow(RangeError);
        a.expect(() => QREncode("hi", { mask: 8 })).toThrow(RangeError);
        a.expect(() => QREncode("a".repeat(2954))).toThrow();
    });

    t.it("rejects hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => QREncode(x));
    });
});

m.fn("QRToString", (t) => {
    t.it("renders multi-line Unicode half-block string", (a) => {
        const s = QRToString("hello", { ecc: "L" });
        a.expect(s).toBeTypeOf("string");
        a.expect(s.length).toBeGreaterThan(20);
        a.expect(s).toContain("\n");
    });
});

m.run();

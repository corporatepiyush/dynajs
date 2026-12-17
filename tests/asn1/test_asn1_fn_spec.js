// covers: contract dyna:asn1.* -- function-level spec for ASN.1 DER node builders, encode, decode, and OID
import { ASN1 } from "dyna:asn1";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:asn1");
const u8 = (arr) => new Uint8Array(arr);

function hexOf(bytes) {
    return Array.from(bytes, (b) => b.toString(16).padStart(2, "0")).join("");
}

function fromHex(h) {
    if (!h) return new Uint8Array(0);
    const out = new Uint8Array(h.length / 2);
    for (let i = 0; i < out.length; i++) out[i] = parseInt(h.slice(i * 2, i * 2 + 2), 16);
    return out;
}

const asn1NodeGen = {
    generate(rng, depth = 0) {
        const maxKind = depth >= 2 ? 12 : 15;
        const k = rng.int(0, maxKind);
        if (k === 0) return ASN1.int(rng.int(-100000, 100000));
        if (k === 1) return ASN1.int(BigInt(rng.int(1, 100000)) * 1000000000000000n);
        if (k === 2) return ASN1.bool(rng.bool(0.5));
        if (k === 3) return ASN1.null();
        if (k === 4) return ASN1.octets(rng.bytes(0, 16));
        if (k === 5) {
            const len = rng.int(1, 8);
            const raw = rng.bytes(len, len);
            const unused = rng.int(0, 7);
            raw[raw.length - 1] &= (~((1 << unused) - 1)) & 0xff;
            return ASN1.bitString(raw, unused);
        }
        if (k === 6) {
            const first = rng.int(0, 2);
            const second = first < 2 ? rng.int(0, 39) : rng.int(0, 1000);
            const tail = rng.int(0, 100000);
            return ASN1.oid(`${first}.${second}.${tail}`);
        }
        if (k === 7) return ASN1.utf8(rng.utf8(0, 16));
        if (k === 8) return ASN1.ia5String(rng.ascii(0, 16));
        if (k === 9) return ASN1.bmpString(rng.ascii(0, 12));
        if (k === 10) return ASN1.universalString(rng.utf8(0, 12));
        if (k === 11) return ASN1.printable("CN=Test-" + rng.int(0, 9999));
        if (k === 12) return rng.bool(0.5) ? ASN1.utcTime("260816123456Z") : ASN1.generalizedTime("20260816123456Z");
        if (k === 13) return ASN1.context(rng.int(0, 15), rng.bytes(0, 8));
        if (k === 14) {
            const n = rng.int(0, 3);
            const kids = [];
            for (let i = 0; i < n; i++) kids.push(this.generate(rng, depth + 1));
            return ASN1.seq(kids);
        }
        const n = rng.int(0, 3);
        const kids = [];
        for (let i = 0; i < n; i++) kids.push(this.generate(rng, depth + 1));
        return ASN1.contextC(rng.int(0, 15), kids);
    },
    shrink() {
        return [];
    },
};

function makeNestedDerSeq(depth) {
    let cur = u8([0x05, 0x00]);
    for (let i = 0; i < depth; i++) {
        const len = cur.length;
        let hdr;
        if (len < 128) {
            hdr = u8([0x30, len]);
        } else if (len < 256) {
            hdr = u8([0x30, 0x81, len]);
        } else {
            hdr = u8([0x30, 0x82, (len >> 8) & 0xff, len & 0xff]);
        }
        const next = new Uint8Array(hdr.length + len);
        next.set(hdr, 0);
        next.set(cur, hdr.length);
        cur = next;
    }
    return cur;
}

m.cls("ASN1", (c) => {
    c.fn("encode", (t) => {
        t.it("encodes length-form boundaries (127, 128, 256) and roundtrips generated node trees byte-identically", (a) => {
            const b127 = new Uint8Array(127).fill(0x5a);
            const b128 = new Uint8Array(128).fill(0x5a);
            const b256 = new Uint8Array(256).fill(0x5a);
            a.expect(hexOf(ASN1.encode(ASN1.octets(b127)))).toBe("047f" + "5a".repeat(127));
            a.expect(hexOf(ASN1.encode(ASN1.octets(b128)))).toBe("048180" + "5a".repeat(128));
            a.expect(hexOf(ASN1.encode(ASN1.octets(b256)))).toBe("04820100" + "5a".repeat(256));

            verify.roundtrip(a, {
                encode: (node) => ASN1.encode(node),
                decode: (der) => ASN1.decode(der),
                gen: asn1NodeGen,
                trials: 80,
                seed: 6001,
                compare: (decoded, original) => hexOf(ASN1.encode(decoded)) === hexOf(ASN1.encode(original)),
            });
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => ASN1.encode(x));
            verify.prototypeIntegrity(a, () => {
                ASN1.encode(ASN1.seq([ASN1.int(1), ASN1.null()]));
            });
        });
    });

    c.fn("decode", (t) => {
        t.it("accepts Uint8Array and SharedArrayBuffer, rejects non-byte TypedArrays with TypeError", (a) => {
            const der = ASN1.encode(ASN1.int(42));
            const sab = new SharedArrayBuffer(der.length);
            new Uint8Array(sab).set(der);
            a.expect(ASN1.decode(sab).value).toBe(42);
            a.expect(() => ASN1.decode(new Int32Array(4))).toThrow(TypeError);
        });

        t.it("rejects non-canonical DER, indefinite-length, truncated, trailing-byte, and depth-bomb (>256) inputs", (a) => {
            verify.rejectsAll(a, (raw) => ASN1.decode(raw), [
                u8([]),
                // Indefinite length (BER-only, forbidden in DER)
                u8([0x30, 0x80, 0x05, 0x00, 0x00, 0x00]),
                // Non-minimal length form (0x81 0x01 instead of 0x01)
                u8([0x04, 0x81, 0x01, 0xaa]),
                // Non-minimal INTEGER (redundant leading 0x00)
                u8([0x02, 0x02, 0x00, 0x01]),
                // Non-minimal INTEGER (redundant leading 0xff)
                u8([0x02, 0x02, 0xff, 0x80]),
                // Empty INTEGER
                u8([0x02, 0x00]),
                // Non-canonical BOOLEAN (0x01 instead of 0xff)
                u8([0x01, 0x01, 0x01]),
                // Non-empty NULL
                u8([0x05, 0x01, 0x00]),
                // BIT STRING with unused bits > 7
                u8([0x03, 0x02, 0x08, 0x00]),
                // BIT STRING with non-zero trailing pad bit
                u8([0x03, 0x02, 0x01, 0x01]),
                // Empty BIT STRING (missing unused-bits octet)
                u8([0x03, 0x00]),
                // Truncated OCTET STRING
                u8([0x04, 0x05, 0x01, 0x02]),
                // Trailing extra byte after valid NULL
                u8([0x05, 0x00, 0x00]),
                // Invalid UTF-8 in UTF8String
                u8([0x0c, 0x02, 0xff, 0xfe]),
                // Depth bomb (>256 levels)
                makeNestedDerSeq(260),
            ]);
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => ASN1.decode(x));
            verify.prototypeIntegrity(a, () => {
                ASN1.decode(fromHex("30050201010500"));
            });
        });
    });

    c.fn("seq", (t) => {
        t.it("builds universal SEQUENCE (tag 16, constructed) preserving child order", (a) => {
            const node = ASN1.seq([ASN1.int(2), ASN1.int(1)]);
            a.expect(node.cls).toBe(0);
            a.expect(node.tag).toBe(16);
            a.expect(node.constructed).toBe(true);
            a.expect(hexOf(ASN1.encode(node))).toBe("3006020102020101");
            a.expect(hexOf(ASN1.encode(ASN1.seq([])))).toBe("3000");
        });
    });

    c.fn("set", (t) => {
        t.it("builds universal SET (tag 17, constructed) and sorts DER-encoded children canonically", (a) => {
            const outOfOrder = ASN1.encode(ASN1.set([ASN1.int(30), ASN1.int(1), ASN1.int(300), ASN1.int(5)]));
            const sorted = ASN1.encode(ASN1.set([ASN1.int(1), ASN1.int(5), ASN1.int(30), ASN1.int(300)]));
            a.expect(hexOf(outOfOrder)).toBe(hexOf(sorted));
            a.expect(hexOf(outOfOrder)).toBe("310d02010102010502011e0202012c");
        });
    });

    c.fn("int", (t) => {
        t.param("minimal two's complement DER INTEGER vectors", [
            { val: 0, hex: "020100" },
            { val: 127, hex: "02017f" },
            { val: 128, hex: "02020080" },
            { val: -1, hex: "0201ff" },
            { val: -128, hex: "020180" },
            { val: -129, hex: "0202ff7f" },
            { val: 2147483647, hex: "02047fffffff" },
            { val: -2147483648, hex: "020480000000" },
            { val: 9223372036854775807n, hex: "02087fffffffffffffff" },
            { val: -9223372036854775808n, hex: "02088000000000000000" },
        ], (a, row) => {
            const der = ASN1.encode(ASN1.int(row.val));
            a.expect(hexOf(der)).toBe(row.hex);
            a.expect(ASN1.decode(der).value).toBe(row.val);
        });

        t.it("rejects non-integers, NaN, Infinity, and BigInt exceeding 64 content bytes", (a) => {
            verify.rejectsAll(a, (v) => ASN1.encode(ASN1.int(v)), [
                1.5,
                NaN,
                Infinity,
                -Infinity,
                1n << 520n,
            ]);
        });
    });

    c.fn("bool", (t) => {
        t.it("encodes true as 0101ff and false as 010100", (a) => {
            a.expect(hexOf(ASN1.encode(ASN1.bool(true)))).toBe("0101ff");
            a.expect(hexOf(ASN1.encode(ASN1.bool(false)))).toBe("010100");
            a.expect(ASN1.decode(fromHex("0101ff")).value).toBe(true);
            a.expect(ASN1.decode(fromHex("010100")).value).toBe(false);
        });
    });

    c.fn("null", (t) => {
        t.it("encodes NULL as 0500 and decodes to null", (a) => {
            const der = ASN1.encode(ASN1.null());
            a.expect(hexOf(der)).toBe("0500");
            a.expect(ASN1.decode(der).value).toBe(null);
        });
    });

    c.fn("octets", (t) => {
        t.it("encodes and decodes empty and non-empty OCTET STRING", (a) => {
            a.expect(hexOf(ASN1.encode(ASN1.octets(u8([]))))).toBe("0400");
            a.expect(hexOf(ASN1.encode(ASN1.octets(u8([0x61, 0x62]))))).toBe("04026162");
            a.expect(ASN1.decode(fromHex("04026162")).value).toEqual(u8([0x61, 0x62]));
        });
    });

    c.fn("bitString", (t) => {
        t.it("encodes unused bit counts 0..7 and rejects invalid unused counts or non-zero pad bits", (a) => {
            a.expect(hexOf(ASN1.encode(ASN1.bitString(u8([]), 0)))).toBe("030100");
            a.expect(hexOf(ASN1.encode(ASN1.bitString(u8([0x80]), 0)))).toBe("03020080");
            a.expect(hexOf(ASN1.encode(ASN1.bitString(u8([0x40]), 3)))).toBe("03020340");

            const dec = ASN1.decode(fromHex("03020340")).value;
            a.expect(dec.unused).toBe(3);
            a.expect(dec.bytes).toEqual(u8([0x40]));

            a.expect(() => ASN1.encode(ASN1.bitString(u8([0x80]), 8))).toThrow();
            a.expect(() => ASN1.encode(ASN1.bitString(u8([0x80]), -1))).toThrow();
            a.expect(() => ASN1.encode(ASN1.bitString(u8([]), 1))).toThrow();
        });
    });

    c.fn("oid", (t) => {
        t.param("RFC/X.690 OID vectors", [
            { oid: "1.2.840.113549.1.1.11", hex: "06092a864886f70d01010b" },
            { oid: "1.3.6.1.4.1.11129.2.4.2", hex: "060a2b06010401d679020402" },
            { oid: "0.39", hex: "060127" },
            { oid: "1.0", hex: "060128" },
            { oid: "2.0", hex: "060150" },
            { oid: "2.999", hex: "06028837" },
        ], (a, row) => {
            const der = ASN1.encode(ASN1.oid(row.oid));
            a.expect(hexOf(der)).toBe(row.hex);
            a.expect(ASN1.decode(der).value).toBe(row.oid);
        });

        t.it("rejects malformed OIDs", (a) => {
            verify.rejectsAll(a, (s) => ASN1.encode(ASN1.oid(s)), [
                "",
                "1",
                "3.0",
                "0.40",
                "1.40",
                "1.2.abc",
                "1..2",
            ]);
        });
    });

    c.fn("utf8", (t) => {
        t.it("encodes and decodes UTF8String (tag 12)", (a) => {
            const der = ASN1.encode(ASN1.utf8("h\u00e9llo"));
            a.expect(hexOf(der)).toBe("0c0668c3a96c6c6f");
            a.expect(ASN1.decode(der).value).toBe("h\u00e9llo");
        });
    });

    c.fn("ia5String", (t) => {
        t.it("encodes ASCII IA5String (tag 22) and refuses non-ASCII", (a) => {
            const der = ASN1.encode(ASN1.ia5String("user@example.com"));
            a.expect(der[0]).toBe(22);
            a.expect(ASN1.decode(der).value).toBe("user@example.com");
            a.expect(() => ASN1.encode(ASN1.ia5String("caf\u00e9"))).toThrow();
        });
    });

    c.fn("bmpString", (t) => {
        t.it("encodes UCS-2 BE BMPString (tag 30) and refuses supplementary code points and lone surrogates", (a) => {
            const der = ASN1.encode(ASN1.bmpString("A\u00e9"));
            a.expect(der[0]).toBe(30);
            a.expect(hexOf(der)).toBe("1e04004100e9");
            a.expect(ASN1.decode(der).value).toBe("A\u00e9");

            a.expect(() => ASN1.encode(ASN1.bmpString("\u{1F600}"))).toThrow();
            a.expect(() => ASN1.encode(ASN1.bmpString("\ud800"))).toThrow();
        });
    });

    c.fn("universalString", (t) => {
        t.it("encodes UCS-4 BE UniversalString (tag 28) including supplementary code points and refuses lone surrogates", (a) => {
            const der = ASN1.encode(ASN1.universalString("A\u{1F600}"));
            a.expect(der[0]).toBe(28);
            a.expect(hexOf(der)).toBe("1c08000000410001f600");
            a.expect(ASN1.decode(der).value).toBe("A\u{1F600}");

            a.expect(() => ASN1.encode(ASN1.universalString("\udc00"))).toThrow();
        });
    });

    c.fn("printable", (t) => {
        t.it("encodes and decodes PrintableString (tag 19)", (a) => {
            const der = ASN1.encode(ASN1.printable("Hello"));
            a.expect(hexOf(der)).toBe("130548656c6c6f");
            a.expect(ASN1.decode(der).value).toBe("Hello");
        });
    });

    c.fn("utcTime", (t) => {
        t.it("encodes and decodes UTCTime (tag 23)", (a) => {
            const der = ASN1.encode(ASN1.utcTime("260816123456Z"));
            a.expect(hexOf(der)).toBe("170d3236303831363132333435365a");
            a.expect(ASN1.decode(der).value).toBe("260816123456Z");
        });
    });

    c.fn("generalizedTime", (t) => {
        t.it("encodes and decodes GeneralizedTime (tag 24)", (a) => {
            const der = ASN1.encode(ASN1.generalizedTime("20260816123456Z"));
            a.expect(hexOf(der)).toBe("180f32303236303831363132333435365a");
            a.expect(ASN1.decode(der).value).toBe("20260816123456Z");
        });
    });

    c.fn("context", (t) => {
        t.it("encodes context-specific primitive [tag] with raw bytes", (a) => {
            const node = ASN1.context(0, u8([0xab]));
            a.expect(node.cls).toBe(2);
            a.expect(node.tag).toBe(0);
            a.expect(node.constructed).toBe(false);
            const der = ASN1.encode(node);
            a.expect(hexOf(der)).toBe("8001ab");
            const dec = ASN1.decode(der);
            a.expect(dec.cls).toBe(2);
            a.expect(dec.tag).toBe(0);
            a.expect(dec.constructed).toBe(false);
            a.expect(dec.value).toEqual(u8([0xab]));
        });
    });

    c.fn("contextC", (t) => {
        t.it("encodes context-specific constructed [tag] wrapping child nodes", (a) => {
            const node = ASN1.contextC(0, [ASN1.int(1)]);
            a.expect(node.cls).toBe(2);
            a.expect(node.tag).toBe(0);
            a.expect(node.constructed).toBe(true);
            const der = ASN1.encode(node);
            a.expect(hexOf(der)).toBe("a003020101");
            const dec = ASN1.decode(der);
            a.expect(dec.cls).toBe(2);
            a.expect(dec.tag).toBe(0);
            a.expect(dec.constructed).toBe(true);
            a.expect(hexOf(ASN1.encode(dec))).toBe("a003020101");
        });
    });
});

m.run();

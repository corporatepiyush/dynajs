// covers: contract dyna:validate.* -- function-level spec for all 27 validators with positive, adversarial, NUL, homoglyph, and hostile-arg matrices
import { describeModule, gen, match, verify } from "dyna:test";
import * as V from "dyna:validate";

const m = describeModule("dyna:validate");

function checkHostileBoolOrThrow(a, fn) {
    verify.hostileArgs(a, (x) => {
        const res = fn(x);
        a.eq(typeof res, "boolean");
        return res;
    });
}

m.fn("isAlpha", (t) => {
    t.param("accepts ASCII letters and rejects digits, spaces, NUL, homoglyphs", [
        { s: "abc", want: true },
        { s: "XYZ", want: true },
        { s: "aBcDeFgHiJkLmNoPqRsTuVwXyZ", want: true },
        { s: "", want: false },
        { s: "abc1", want: false },
        { s: "abc def", want: false },
        { s: "abc\0def", want: false },
        { s: "аbc", want: false }, // Cyrillic 'а' (U+0430)
        { s: "café", want: false },
        { s: "a".repeat(4096), want: true },
    ], (a, row) => { a.expect(V.isAlpha(row.s)).toBe(row.want); });

    t.it("enforces 4096-byte cap, handles hostile arguments, and preserves prototypes", (a) => {
        a.expect(() => V.isAlpha("a".repeat(4097))).toThrow(RangeError);
        checkHostileBoolOrThrow(a, (x) => V.isAlpha(x));
        verify.prototypeIntegrity(a, () => { V.isAlpha("hello"); });
    });
});

m.fn("isAlphanumeric", (t) => {
    t.param("accepts ASCII letters/digits and rejects punctuation, NUL, homoglyphs", [
        { s: "abc123", want: true },
        { s: "0", want: true },
        { s: "Z9", want: true },
        { s: "", want: false },
        { s: "abc_123", want: false },
        { s: "abc-123", want: false },
        { s: "abc\x00123", want: false },
        { s: "１２３", want: false }, // fullwidth digits
        { s: "а1", want: false }, // Cyrillic 'а'
    ], (a, row) => { a.expect(V.isAlphanumeric(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isAlphanumeric(x)); });
});

m.fn("isAscii", (t) => {
    t.param("accepts non-empty <0x80 strings and rejects empty or non-ASCII", [
        { s: "hello! ~", want: true },
        { s: "\x01\x7f", want: true },
        { s: "", want: false },
        { s: "\x80", want: false },
        { s: "café", want: false },
        { s: "а", want: false },
        { s: "😀", want: false },
    ], (a, row) => { a.expect(V.isAscii(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isAscii(x)); });
});

m.fn("isEmail", (t) => {
    t.param("validates practical email grammar and rejects adversarial inputs", [
        { s: "user@example.com", want: true },
        { s: "first.last+tag@sub.example.co.uk", want: true },
        { s: "a@b.co", want: true },
        { s: "", want: false },
        { s: "plainaddress", want: false },
        { s: "@example.com", want: false },
        { s: "user@", want: false },
        { s: "user@.example.com", want: false },
        { s: "user@example..com", want: false },
        { s: ".user@example.com", want: false },
        { s: "user.@example.com", want: false },
        { s: "us..er@example.com", want: false },
        { s: '"quoted"@example.com', want: false },
        { s: "user(comment)@example.com", want: false },
        { s: "user@example.com\0", want: false },
        { s: "user@exаmple.com", want: false }, // Cyrillic 'а'
        { s: `${"a".repeat(65)}@example.com`, want: false },
        { s: `user@${"a".repeat(255)}.com`, want: false },
    ], (a, row) => { a.expect(V.isEmail(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isEmail(x)); });
});

m.fn("isCreditCard", (t) => {
    t.param("checks Luhn checksum over 12..19 digits and rejects malformed strings", [
        { s: "4532015112830366", want: true },
        { s: "4532-0151-1283-0366", want: true },
        { s: "4532 0151 1283 0366", want: true },
        { s: "4532015112830367", want: false }, // bad check digit
        { s: "", want: false },
        { s: "45320151128", want: false }, // 11 digits (too short)
        { s: "45320151128303660000", want: false }, // 20 digits (too long)
        { s: "4532015112830366\0", want: false },
        { s: "453201511283036a", want: false },
        { s: "４５３２０１５１１２８３０３６６", want: false },
    ], (a, row) => { a.expect(V.isCreditCard(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isCreditCard(x)); });
});

m.fn("isIBAN", (t) => {
    t.param("validates country length and mod-97 checksum", [
        { s: "GB82WEST12345698765432", want: true },
        { s: "DE89370400440532013000", want: true },
        { s: "FR7630006000011234567890189", want: true },
        { s: "GB82WEST12345698765433", want: false }, // bad checksum
        { s: "GB82WEST1234569876543", want: false }, // wrong length
        { s: "ZZ82WEST12345698765432", want: false }, // unknown country
        { s: "", want: false },
        { s: "GB82WEST12345698765432\0", want: false },
        { s: "GВ82WEST12345698765432", want: false }, // Cyrillic 'В'
    ], (a, row) => { a.expect(V.isIBAN(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isIBAN(x)); });
});

m.fn("isDomain", (t) => {
    t.param("validates RFC 1035 domain labels and rejects IP literals, NUL, homoglyphs", [
        { s: "example.com", want: true },
        { s: "sub-1.example.co.uk", want: true },
        { s: "xn--bcher-kva.example", want: true },
        { s: "", want: false },
        { s: "127.0.0.1", want: false },
        { s: "-example.com", want: false },
        { s: "example-.com", want: false },
        { s: "example..com", want: false },
        { s: `${"a".repeat(64)}.com`, want: false },
        { s: "example.com\0", want: false },
        { s: "exаmple.com", want: false },
    ], (a, row) => { a.expect(V.isDomain(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isDomain(x)); });
});

m.fn("isURL", (t) => {
    t.param("accepts valid URLs and rejects malformed or hostless special URLs", [
        { s: "https://example.com/path?q=1#frag", want: true },
        { s: "http://[::1]:8080/", want: true },
        { s: "ws://localhost:3000/ws", want: true },
        { s: "mailto:user@example.com", want: true },
        { s: "", want: false },
        { s: "not a url", want: false },
        { s: "http://", want: false },
        { s: "https://", want: false },
        { s: "://missing-scheme.com", want: false },
        { s: "https://ex\x00ample.com/", want: false },
        { s: "http://example.com:99999/", want: false },
    ], (a, row) => { a.expect(V.isURL(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isURL(x)); });
});

m.fn("isSlug", (t) => {
    t.param("enforces lowercase letters/digits/single hyphens up to 64 chars", [
        { s: "hello-world-123", want: true },
        { s: "a", want: true },
        { s: "a".repeat(64), want: true },
        { s: "a".repeat(65), want: false },
        { s: "", want: false },
        { s: "Hello-World", want: false },
        { s: "-leading", want: false },
        { s: "trailing-", want: false },
        { s: "double--hyphen", want: false },
        { s: "under_score", want: false },
        { s: "slug\0x", want: false },
        { s: "slüg", want: false },
    ], (a, row) => { a.expect(V.isSlug(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isSlug(x)); });
});

m.fn("isUUID", (t) => {
    t.param("accepts canonical 8-4-4-4-12 UUIDs only", [
        { s: "550e8400-e29b-41d4-a716-446655440000", want: true },
        { s: "550E8400-E29B-41D4-A716-446655440000", want: true },
        { s: "00000000-0000-0000-0000-000000000000", want: true },
        { s: "550e8400e29b41d4a716446655440000", want: false },
        { s: "{550e8400-e29b-41d4-a716-446655440000}", want: false },
        { s: "urn:uuid:550e8400-e29b-41d4-a716-446655440000", want: false },
        { s: "550e8400-e29b-41d4-a716-44665544000g", want: false },
        { s: "550e8400-e29b-41d4-a716-446655440000\0", want: false },
        { s: "", want: false },
    ], (a, row) => { a.expect(V.isUUID(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isUUID(x)); });
});

m.fn("isJWT", (t) => {
    // {"alg":"HS256","typ":"JWT"} . {"sub":"123"} . sig
    const hs256 = "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJzdWIiOiIxMjMifQ.c2ln";
    // {"alg":"none"} . {} .
    const algNone = "eyJhbGciOiJub25lIn0.e30.";

    t.param("validates compact JWS shape and header alg", [
        { s: hs256, opts: undefined, want: true },
        { s: hs256, opts: { algs: ["HS256", "EdDSA"] }, want: true },
        { s: hs256, opts: { algs: ["EdDSA"] }, want: false },
        { s: algNone, opts: undefined, want: false },
        { s: algNone, opts: { algs: ["HS256"] }, want: false },
        { s: "only.two", opts: undefined, want: false },
        { s: "a.b.c.d", opts: undefined, want: false },
        { s: "!!!.e30.c2ln", opts: undefined, want: false },
        { s: "e30.e30.c2ln", opts: undefined, want: false }, // header has no alg
        { s: `${hs256}\0`, opts: undefined, want: false },
        { s: "", opts: undefined, want: false },
    ], (a, row) => {
        a.expect(row.opts === undefined ? V.isJWT(row.s) : V.isJWT(row.s, row.opts)).toBe(row.want);
    });

    t.it("enforces strict opts validation, rejects NUL in alg, and handles hostile args", (a) => {
        a.expect(() => V.isJWT(hs256, { algs: ["HS256\0"] })).toThrow(TypeError);
        a.expect(() => V.isJWT(hs256, { unknown: 1 })).toThrow(TypeError);
        a.expect(() => V.isJWT(hs256, "HS256")).toThrow(TypeError);
        a.expect(() => V.isJWT(hs256, null)).toThrow(TypeError);
        const badOpts = { get algs() { throw new RangeError("boom"); } };
        a.expect(() => V.isJWT(hs256, badOpts)).toThrow(RangeError);
        checkHostileBoolOrThrow(a, (x) => V.isJWT(x));
        verify.hostileArgs(a, (x) => V.isJWT(hs256, x));
    });
});

m.fn("isSemver", (t) => {
    t.param("validates Semver 2.0.0 strings", [
        { s: "1.0.0", want: true },
        { s: "0.0.0", want: true },
        { s: "1.2.3-alpha.1+build.42", want: true },
        { s: "1.0", want: false },
        { s: "01.2.3", want: false },
        { s: "1.2.3-", want: false },
        { s: "1.2.3+", want: false },
        { s: "1.2.3\0", want: false },
        { s: "", want: false },
    ], (a, row) => { a.expect(V.isSemver(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isSemver(x)); });
});

m.fn("isE164", (t) => {
    t.param("validates ITU-T E.164 phone numbers", [
        { s: "+14155552671", want: true },
        { s: "+442071838750", want: true },
        { s: "12345678", want: true },
        { s: "+123456789012345", want: true },
        { s: "+1234567", want: false }, // 7 digits
        { s: "+1234567890123456", want: false }, // 16 digits
        { s: "++14155552671", want: false },
        { s: "+1415-555-2671", want: false },
        { s: "+14155552671\0", want: false },
        { s: "", want: false },
    ], (a, row) => { a.expect(V.isE164(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isE164(x)); });
});

m.fn("isIPv4", (t) => {
    t.param("validates strict dotted-quad IPv4 addresses", [
        { s: "0.0.0.0", want: true },
        { s: "127.0.0.1", want: true },
        { s: "255.255.255.255", want: true },
        { s: "256.0.0.1", want: false },
        { s: "01.2.3.4", want: false },
        { s: "1.2.3", want: false },
        { s: "1.2.3.4.5", want: false },
        { s: " 1.2.3.4", want: false },
        { s: "1.2.3.4\0", want: false },
        { s: "::1", want: false },
        { s: "", want: false },
    ], (a, row) => { a.expect(V.isIPv4(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isIPv4(x)); });
});

m.fn("isIPv6", (t) => {
    t.param("validates RFC 4291 IPv6 addresses without zone IDs", [
        { s: "::", want: true },
        { s: "::1", want: true },
        { s: "2001:db8::1", want: true },
        { s: "::ffff:192.0.2.128", want: true },
        { s: "fe80::1%eth0", want: false }, // zone id refused
        { s: "2001::db8::1", want: false }, // double ::
        { s: "2001:db8:1:2:3:4:5:6:7", want: false }, // 9 groups
        { s: "2001:db8::1\0", want: false },
        { s: "127.0.0.1", want: false },
        { s: "", want: false },
    ], (a, row) => { a.expect(V.isIPv6(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isIPv6(x)); });
});

m.fn("isIP", (t) => {
    t.it("equals isIPv4(s) || isIPv6(s) differentially across valid and random strings", (a) => {
        const samples = [
            "0.0.0.0", "192.168.1.1", "256.1.1.1", "::1", "2001:db8::1",
            "fe80::1%lo0", "::ffff:10.0.0.1", "example.com", "", "1.2.3.4\0",
        ];
        for (const s of samples) {
            a.expect(V.isIP(s)).toBe(V.isIPv4(s) || V.isIPv6(s));
        }
        verify.differential(a, {
            impl: (s) => V.isIP(s),
            oracle: (s) => V.isIPv4(s) || V.isIPv6(s),
            gen: gen.ascii({ min: 0, max: 48 }),
            trials: 120,
            seed: 4291,
        });
        checkHostileBoolOrThrow(a, (x) => V.isIP(x));
    });
});

m.fn("isPort", (t) => {
    t.param("validates decimal port numbers 0..65535 without sign or leading zeros", [
        { s: "0", want: true },
        { s: "80", want: true },
        { s: "443", want: true },
        { s: "65535", want: true },
        { s: "65536", want: false },
        { s: "00", want: false },
        { s: "080", want: false },
        { s: "+80", want: false },
        { s: "-1", want: false },
        { s: "80\0", want: false },
        { s: "80 ", want: false },
        { s: "", want: false },
    ], (a, row) => { a.expect(V.isPort(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isPort(x)); });
});

m.fn("isBase64", (t) => {
    t.param("validates canonical padded RFC 4648 base64 with zero pad bits", [
        { s: "SGVsbG8=", want: true },
        { s: "Zg==", want: true },
        { s: "Zm8=", want: true },
        { s: "Zm9v", want: true },
        { s: "Zh==", want: false }, // non-zero pad bits
        { s: "SGVsbG8", want: false }, // missing padding
        { s: "SGVs_G8=", want: false }, // url alphabet char
        { s: "SGVsbG8=\0", want: false },
        { s: "====", want: false },
    ], (a, row) => { a.expect(V.isBase64(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isBase64(x)); });
});

m.fn("isBase64Url", (t) => {
    t.param("validates canonical unpadded RFC 4648 sec.5 base64url", [
        { s: "SGVsbG8", want: true },
        { s: "Zg", want: true },
        { s: "Zm8", want: true },
        { s: "Zm9v", want: true },
        { s: "ab-_cdef", want: true },
        { s: "SGVsbG8=", want: false }, // padded rejected
        { s: "Zh", want: false }, // non-zero pad bits
        { s: "ab+/cd", want: false }, // std alphabet rejected
        { s: "a", want: false }, // length % 4 === 1 impossible
        { s: "Zm9v\0", want: false },
    ], (a, row) => { a.expect(V.isBase64Url(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isBase64Url(x)); });
});

m.fn("isHex", (t) => {
    t.param("validates even-length hexadecimal strings", [
        { s: "00", want: true },
        { s: "deadBEEF", want: true },
        { s: "0123456789abcdefABCDEF", want: true },
        { s: "", want: false },
        { s: "a", want: false }, // odd length
        { s: "0xdead", want: false },
        { s: "zz", want: false },
        { s: "de\0ad", want: false },
    ], (a, row) => { a.expect(V.isHex(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isHex(x)); });
});

m.fn("isHexColor", (t) => {
    t.param("validates #RGB, #RRGGBB, and #RRGGBBAA", [
        { s: "#fff", want: true },
        { s: "#123456", want: true },
        { s: "#aAbBcCdD", want: true },
        { s: "ffffff", want: false }, // missing #
        { s: "#ffff", want: false }, // 4 hex digits
        { s: "#12345", want: false },
        { s: "#1234567", want: false },
        { s: "#ggg", want: false },
        { s: "#fff\0", want: false },
        { s: "", want: false },
    ], (a, row) => { a.expect(V.isHexColor(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isHexColor(x)); });
});

m.fn("isJSON", (t) => {
    t.param("validates JSON values and respects the 4096-byte cap", [
        { s: '{"a":1,"b":[true,null,"x"]}', want: true },
        { s: "null", want: true },
        { s: "42", want: true },
        { s: '"hello"', want: true },
        { s: "[]", want: true },
        { s: "{bad}", want: false },
        { s: '{"a":1,}', want: false },
        { s: "", want: false },
        { s: '{"a":1}\0', want: false },
        { s: `"${"a".repeat(4094)}"`, want: true }, // 4096 bytes
    ], (a, row) => { a.expect(V.isJSON(row.s)).toBe(row.want); });

    t.it("enforces 4096-byte cap and handles hostile arguments", (a) => {
        a.expect(() => V.isJSON(`"${"a".repeat(4095)}"`)).toThrow(RangeError);
        checkHostileBoolOrThrow(a, (x) => V.isJSON(x));
    });
});

m.fn("isMimeType", (t) => {
    t.param("validates RFC 6838 type/subtype and optional parameters", [
        { s: "text/plain", want: true },
        { s: "application/json; charset=utf-8", want: true },
        { s: "application/vnd.api+json", want: true },
        { s: "text/", want: false },
        { s: "/plain", want: false },
        { s: "text/plain/extra", want: false },
        { s: "text/plain\0", want: false },
        { s: "", want: false },
    ], (a, row) => { a.expect(V.isMimeType(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isMimeType(x)); });
});

m.fn("isRFC3339", (t) => {
    t.param("validates RFC 3339 timestamps including leap second :60", [
        { s: "2026-12-16T05:55:07Z", want: true },
        { s: "2024-02-29T23:59:59.123456+05:30", want: true },
        { s: "2016-12-31T23:59:60Z", want: true }, // leap second
        { s: "2023-02-29T00:00:00Z", want: false }, // non-leap year
        { s: "2026-12-16 05:55:07Z", want: false }, // space instead of T
        { s: "2026-12-16T05:55:07", want: false }, // missing offset
        { s: "2026-12-16T24:00:00Z", want: false },
        { s: "2026-12-16T05:55:07Z\0", want: false },
        { s: "", want: false },
    ], (a, row) => { a.expect(V.isRFC3339(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isRFC3339(x)); });
});

m.fn("isDateString", (t) => {
    t.param("validates strict YYYY-MM-DD calendar dates including leap years", [
        { s: "2024-02-29", want: true },
        { s: "2000-02-29", want: true },
        { s: "1900-02-29", want: false },
        { s: "2023-02-29", want: false },
        { s: "2026-13-01", want: false },
        { s: "2026-04-31", want: false },
        { s: "2026-1-01", want: false },
        { s: "2026-01-01\0", want: false },
        { s: "", want: false },
    ], (a, row) => { a.expect(V.isDateString(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isDateString(x)); });
});

m.fn("isNumeric", (t) => {
    t.param("validates signed decimal numbers and rejects exponent notation", [
        { s: "0", want: true },
        { s: "-42", want: true },
        { s: "+3.14159", want: true },
        { s: "1e5", want: false },
        { s: "1.2.3", want: false },
        { s: ".", want: false },
        { s: "-", want: false },
        { s: "123\0", want: false },
        { s: " 123", want: false },
        { s: "", want: false },
    ], (a, row) => { a.expect(V.isNumeric(row.s)).toBe(row.want); });

    t.it("handles hostile arguments", (a) => { checkHostileBoolOrThrow(a, (x) => V.isNumeric(x)); });
});

m.fn("isStrongPassword", (t) => {
    t.param("enforces default and custom printable-ASCII class minimums", [
        { s: "Abcd1234!", opts: undefined, want: true },
        { s: "Abcd123!", opts: undefined, want: true },
        { s: "Abc123!", opts: undefined, want: false }, // len 7 < 8
        { s: "abcd1234!", opts: undefined, want: false }, // no upper
        { s: "ABCD1234!", opts: undefined, want: false }, // no lower
        { s: "Abcdefgh!", opts: undefined, want: false }, // no digit
        { s: "Abcd1234", opts: undefined, want: false }, // no symbol
        { s: "Abcd1234!\0", opts: undefined, want: false }, // non-printable NUL
        { s: "Abcd1234!é", opts: undefined, want: false }, // non-ASCII
        { s: "abcdef", opts: { minLength: 6, minUpper: 0, minDigits: 0, minSymbols: 0 }, want: true },
        { s: "aA1!", opts: { minLength: 4, minLower: 1, minUpper: 1, minDigits: 1, minSymbols: 1 }, want: true },
    ], (a, row) => {
        const res = row.opts === undefined ? V.isStrongPassword(row.s) : V.isStrongPassword(row.s, row.opts);
        a.expect(res).toBe(row.want);
    });

    t.it("enforces strict option bags, hostile args, and prototype integrity", (a) => {
        a.expect(() => V.isStrongPassword("Abcd1234!", { bogus: 1 })).toThrow(TypeError);
        a.expect(() => V.isStrongPassword("Abcd1234!", { minLength: -1 })).toThrow(RangeError);
        a.expect({ ok: V.isStrongPassword("Abcd1234!") }).toEqual({ ok: match.any(Boolean) });
        checkHostileBoolOrThrow(a, (x) => V.isStrongPassword(x));
        verify.hostileArgs(a, (x) => V.isStrongPassword("Abcd1234!", x));
        verify.prototypeIntegrity(a, () => {
            V.isStrongPassword("Abcd1234!");
            V.isEmail("a@b.co");
            V.isIPv6("::1");
        });
    });
});

m.run();

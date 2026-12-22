// covers: contract dyna:otp.* -- function-level spec for HOTP/TOTP, keyURIParse/Build, enroll, and throttle
import * as otp from "dyna:otp";
import { qrEncode, qrToString } from "dyna:encoding";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:otp");

const SECRET_SHA1 = "12345678901234567890";
const SECRET_SHA256 = "12345678901234567890123456789012";
const SECRET_SHA512 = "1234567890123456789012345678901234567890123456789012345678901234";

const RFC4226_VECTORS = [
    "755224",
    "287082",
    "359152",
    "969429",
    "338314",
    "254676",
    "287922",
    "162583",
    "399871",
    "520489",
];

const RFC6238_VECTORS = [
    { atSec: 59, sha1: "94287082", sha256: "46119246", sha512: "90693936" },
    { atSec: 1111111109, sha1: "07081804", sha256: "68084774", sha512: "25091201" },
    { atSec: 1111111111, sha1: "14050471", sha256: "67062674", sha512: "99943326" },
    { atSec: 1234567890, sha1: "89005924", sha256: "91819424", sha512: "93441116" },
    { atSec: 2000000000, sha1: "69279037", sha256: "90698825", sha512: "38618901" },
    { atSec: 20000000000, sha1: "65353130", sha256: "77737706", sha512: "47863826" },
];

m.fn("hotpGenerate", (t) => {
    t.it("matches all 10 RFC 4226 Appendix D test vectors for string and Uint8Array secrets", (a) => {
        const secretBytes = new TextEncoder().encode(SECRET_SHA1);
        for (let c = 0; c < RFC4226_VECTORS.length; c++) {
            a.expect(otp.hotpGenerate(SECRET_SHA1, c)).toBe(RFC4226_VECTORS[c]);
            a.expect(otp.hotpGenerate(secretBytes, c, { digits: 6, algo: "sha1" })).toBe(RFC4226_VECTORS[c]);
            a.expect(otp.hotpGenerate(secretBytes, BigInt(c))).toBe(RFC4226_VECTORS[c]);
        }
    });

    t.it("supports digits 6..8, sha1/sha256/sha512, and bigint counters up to 2^64-1", (a) => {
        const d7 = otp.hotpGenerate(SECRET_SHA1, 0, { digits: 7 });
        const d8 = otp.hotpGenerate(SECRET_SHA1, 0, { digits: 8 });
        a.expect(d7).toHaveLength(7);
        a.expect(d8).toHaveLength(8);
        a.expect(d8.endsWith(RFC4226_VECTORS[0])).toBe(true);

        const maxU64 = (1n << 64n) - 1n;
        const cMax = otp.hotpGenerate(SECRET_SHA256, maxU64, { digits: 8, algo: "sha256" });
        a.expect(cMax).toHaveLength(8);
        a.expect(/^\d{8}$/.test(cMax)).toBe(true);

        const c512 = otp.hotpGenerate(SECRET_SHA512, 42n, { digits: 8, algo: "sha512" });
        a.expect(c512).toHaveLength(8);
    });

    t.it("rejects invalid counters, invalid digits/algo, NUL in algo, null/non-object opts, and unknown keys", (a) => {
        verify.rejectsAll(a, (c) => otp.hotpGenerate(SECRET_SHA1, c), [
            -1,
            -1n,
            1.5,
            NaN,
            Infinity,
            1n << 64n,
            "0",
        ]);
        verify.rejectsAll(a, (opts) => otp.hotpGenerate(SECRET_SHA1, 0, opts), [
            null,
            "sha1",
            123,
            { digits: 5 },
            { digits: 9 },
            { algo: "md5" },
            { algo: "sha1\0" },
            { unknownKey: true },
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => otp.hotpGenerate(x, 0));
        verify.hostileArgs(a, (x) => otp.hotpGenerate(SECRET_SHA1, x));
        verify.hostileArgs(a, (x) => otp.hotpGenerate(SECRET_SHA1, 0, x));
        verify.prototypeIntegrity(a, () => {
            otp.hotpGenerate(SECRET_SHA1, 0);
        });
    });
});

m.fn("totpGenerate", (t) => {
    t.it("matches all 18 RFC 6238 Appendix B test vectors across sha1, sha256, and sha512", (a) => {
        for (const v of RFC6238_VECTORS) {
            a.expect(otp.totpGenerate(SECRET_SHA1, { atSec: v.atSec, period: 30, digits: 8, algo: "sha1" })).toBe(v.sha1);
            a.expect(otp.totpGenerate(SECRET_SHA256, { atSec: v.atSec, period: 30, digits: 8, algo: "sha256" })).toBe(v.sha256);
            a.expect(otp.totpGenerate(SECRET_SHA512, { atSec: v.atSec, period: 30, digits: 8, algo: "sha512" })).toBe(v.sha512);
        }
    });

    t.it("defaults to 6 digits, period 30, sha1, and current Unix time when opts omitted", (a) => {
        const live = otp.totpGenerate(SECRET_SHA1);
        a.expect(live).toHaveLength(6);
        a.expect(/^\d{6}$/.test(live)).toBe(true);

        const atZero = otp.totpGenerate(SECRET_SHA1, { atSec: 0 });
        a.expect(atZero).toBe(RFC4226_VECTORS[0]);
        a.expect(otp.totpGenerate(SECRET_SHA1, { atSec: 29 })).toBe(RFC4226_VECTORS[0]);
        a.expect(otp.totpGenerate(SECRET_SHA1, { atSec: 30 })).toBe(RFC4226_VECTORS[1]);
        a.expect(otp.totpGenerate(SECRET_SHA1, { atSec: 60, period: 60 })).toBe(RFC4226_VECTORS[1]);
    });

    t.it("rejects invalid period, atSec, digits, algo, null opts, and unknown keys", (a) => {
        verify.rejectsAll(a, (opts) => otp.totpGenerate(SECRET_SHA1, opts), [
            null,
            42,
            { period: 0 },
            { period: -30 },
            { atSec: -1 },
            { digits: 4 },
            { algo: "sha256\0" },
            { unknownKey: 1 },
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => otp.totpGenerate(x, { atSec: 59 }));
        verify.hostileArgs(a, (x) => otp.totpGenerate(SECRET_SHA1, x));
        verify.prototypeIntegrity(a, () => {
            otp.totpGenerate(SECRET_SHA1, { atSec: 59 });
        });
    });
});

m.fn("hotpVerify", (t) => {
    t.it("verifies exact counter codes for number and bigint counters and returns false on wrong or malformed codes", (a) => {
        for (let c = 0; c < RFC4226_VECTORS.length; c++) {
            a.expect(otp.hotpVerify(SECRET_SHA1, c, RFC4226_VECTORS[c])).toBe(true);
            a.expect(otp.hotpVerify(SECRET_SHA1, BigInt(c), RFC4226_VECTORS[c])).toBe(true);
        }
        a.expect(otp.hotpVerify(SECRET_SHA1, 0, RFC4226_VECTORS[1])).toBe(false);
        a.expect(otp.hotpVerify(SECRET_SHA1, 0, "000000")).toBe(false);
        a.expect(otp.hotpVerify(SECRET_SHA1, 0, "")).toBe(false);
        a.expect(otp.hotpVerify(SECRET_SHA1, 0, "abcdef")).toBe(false);
        a.expect(otp.hotpVerify(SECRET_SHA1, 0, "755224 ")).toBe(false);
        a.expect(otp.hotpVerify(SECRET_SHA1, 0, "75522")).toBe(false);
        a.expect(otp.hotpVerify(SECRET_SHA1, 0, "7552240")).toBe(false);
    });

    t.it("rejects invalid opts and counters", (a) => {
        verify.rejectsAll(a, (opts) => otp.hotpVerify(SECRET_SHA1, 0, RFC4226_VECTORS[0], opts), [
            null,
            { digits: 9 },
            { algo: "sha1\0" },
            { unknownKey: true },
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => otp.hotpVerify(x, 0, RFC4226_VECTORS[0]));
        verify.hostileArgs(a, (x) => otp.hotpVerify(SECRET_SHA1, x, RFC4226_VECTORS[0]));
        verify.hostileArgs(a, (x) => otp.hotpVerify(SECRET_SHA1, 0, x));
        verify.prototypeIntegrity(a, () => {
            otp.hotpVerify(SECRET_SHA1, 0, RFC4226_VECTORS[0]);
        });
    });
});

m.fn("totpVerify", (t) => {
    t.it("verifies RFC 6238 codes within +/- window and rejects outside window or malformed codes", (a) => {
        const c1 = otp.totpGenerate(SECRET_SHA1, { atSec: 30, period: 30, digits: 6 });
        a.expect(otp.totpVerify(SECRET_SHA1, c1, { atSec: 30, window: 0 })).toBe(true);
        a.expect(otp.totpVerify(SECRET_SHA1, c1, { atSec: 60 })).toBe(true);
        a.expect(otp.totpVerify(SECRET_SHA1, c1, { atSec: 0 })).toBe(true);
        a.expect(otp.totpVerify(SECRET_SHA1, c1, { atSec: 90, window: 1 })).toBe(false);
        a.expect(otp.totpVerify(SECRET_SHA1, c1, { atSec: 90, window: 2 })).toBe(true);
        a.expect(otp.totpVerify(SECRET_SHA1, "badcode", { atSec: 30 })).toBe(false);

        const v = RFC6238_VECTORS[3];
        a.expect(otp.totpVerify(SECRET_SHA256, v.sha256, { atSec: v.atSec, period: 30, digits: 8, algo: "sha256", window: 0 })).toBe(true);
    });

    t.it("rejects out-of-range window (>4096 or <0) and unknown keys", (a) => {
        verify.rejectsAll(a, (opts) => otp.totpVerify(SECRET_SHA1, RFC4226_VECTORS[0], opts), [
            null,
            { atSec: 0, window: -1 },
            { atSec: 0, window: 4097 },
            { atSec: 0, period: 0 },
            { atSec: 0, algo: "sha512\0" },
            { atSec: 0, unknownKey: 1 },
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => otp.totpVerify(x, RFC4226_VECTORS[0], { atSec: 0 }));
        verify.hostileArgs(a, (x) => otp.totpVerify(SECRET_SHA1, x, { atSec: 0 }));
        verify.hostileArgs(a, (x) => otp.totpVerify(SECRET_SHA1, RFC4226_VECTORS[0], x));
        verify.prototypeIntegrity(a, () => {
            otp.totpVerify(SECRET_SHA1, RFC4226_VECTORS[0], { atSec: 0 });
        });
    });
});

m.fn("hotpMatch", (t) => {
    t.it("resynchronizes over lookAhead window returning lowest match and next counter for number and bigint", (a) => {
        const hit = otp.hotpMatch(SECRET_SHA1, 0, RFC4226_VECTORS[5], { lookAhead: 10 });
        a.expect(hit).toEqual({ counter: 5, next: 6 });

        const miss = otp.hotpMatch(SECRET_SHA1, 0, RFC4226_VECTORS[5], { lookAhead: 4 });
        a.expect(miss).toBeNull();

        const exact = otp.hotpMatch(SECRET_SHA1, 3, RFC4226_VECTORS[3]);
        a.expect(exact).toEqual({ counter: 3, next: 4 });

        const big = otp.hotpMatch(SECRET_SHA1, 0n, RFC4226_VECTORS[7], { lookAhead: 10 });
        a.expect(big).toEqual({ counter: 7n, next: 8n });

        a.expect(otp.hotpMatch(SECRET_SHA1, 0, "not-digits", { lookAhead: 5 })).toBeNull();
    });

    t.it("rejects out-of-range lookAhead and invalid opts", (a) => {
        verify.rejectsAll(a, (opts) => otp.hotpMatch(SECRET_SHA1, 0, RFC4226_VECTORS[0], opts), [
            null,
            { lookAhead: -1 },
            { lookAhead: 4097 },
            { lookAhead: 1.5 },
            { algo: "sha1\0" },
            { unknownKey: 1 },
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => otp.hotpMatch(x, 0, RFC4226_VECTORS[0]));
        verify.hostileArgs(a, (x) => otp.hotpMatch(SECRET_SHA1, x, RFC4226_VECTORS[0]));
        verify.hostileArgs(a, (x) => otp.hotpMatch(SECRET_SHA1, 0, x));
        verify.prototypeIntegrity(a, () => {
            otp.hotpMatch(SECRET_SHA1, 0, RFC4226_VECTORS[0], { lookAhead: 2 });
        });
    });
});

m.fn("totpMatch", (t) => {
    t.it("enforces drift tracking and lastCounter replay protection per RFC 6238 sections 5.2 and 6", (a) => {
        const atSec = 300;
        const step = 10;
        const codeAt12 = otp.totpGenerate(SECRET_SHA1, { atSec: 12 * 30, period: 30, digits: 6 });

        const m1 = otp.totpMatch(SECRET_SHA1, codeAt12, { atSec, period: 30, window: 3, drift: 0 });
        a.expect(m1).toEqual({ counter: 12, drift: 2 });

        const replay = otp.totpMatch(SECRET_SHA1, codeAt12, {
            atSec,
            period: 30,
            window: 3,
            drift: m1.drift,
            lastCounter: m1.counter,
        });
        a.expect(replay).toBeNull();

        const codeAt13 = otp.totpGenerate(SECRET_SHA1, { atSec: 13 * 30, period: 30, digits: 6 });
        const m2 = otp.totpMatch(SECRET_SHA1, codeAt13, {
            atSec: (step + 1) * 30,
            period: 30,
            window: 1,
            drift: m1.drift,
            lastCounter: m1.counter,
        });
        a.expect(m2).toEqual({ counter: 13, drift: 2 });

        a.expect(otp.totpMatch(SECRET_SHA1, "bad", { atSec, window: 2 })).toBeNull();
    });

    t.it("rejects invalid window, drift, lastCounter, and unknown keys", (a) => {
        verify.rejectsAll(a, (opts) => otp.totpMatch(SECRET_SHA1, RFC4226_VECTORS[0], opts), [
            null,
            { atSec: 0, window: -1 },
            { atSec: 0, window: 4097 },
            { atSec: 0, drift: 1.5 },
            { atSec: 0, lastCounter: 1.5 },
            { atSec: 0, algo: "sha256\0" },
            { atSec: 0, unknownKey: true },
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => otp.totpMatch(x, RFC4226_VECTORS[0], { atSec: 0 }));
        verify.hostileArgs(a, (x) => otp.totpMatch(SECRET_SHA1, x, { atSec: 0 }));
        verify.hostileArgs(a, (x) => otp.totpMatch(SECRET_SHA1, RFC4226_VECTORS[0], x));
        verify.prototypeIntegrity(a, () => {
            otp.totpMatch(SECRET_SHA1, RFC4226_VECTORS[0], { atSec: 0 });
        });
    });
});

m.fn("keyURIParse", (t) => {
    t.it("parses Google Authenticator totp and hotp otpauth:// URIs with percent-decoding, case insensitivity, and defaults", (a) => {
        const k1 = otp.keyURIParse("otpauth://totp/ACME%20Co:alice@example.com?secret=GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ&issuer=ACME+Co&algorithm=SHA256&digits=8&period=60&unknown=ignored");
        a.expect(k1.type).toBe("totp");
        a.expect(k1.issuer).toBe("ACME Co");
        a.expect(k1.account).toBe("alice@example.com");
        a.expect(new TextDecoder().decode(k1.secret)).toBe(SECRET_SHA1);
        a.expect(k1.algo).toBe("sha256");
        a.expect(k1.digits).toBe(8);
        a.expect(k1.period).toBe(60);
        a.expect(k1.counter).toBeUndefined();

        const k2 = otp.keyURIParse("OTPAUTH://HOTP/bob%40example.com?secret=gezdgnbvgy3tqojq&counter=42");
        a.expect(k2.type).toBe("hotp");
        a.expect(k2.issuer).toBeUndefined();
        a.expect(k2.account).toBe("bob@example.com");
        a.expect(k2.algo).toBe("sha1");
        a.expect(k2.digits).toBe(6);
        a.expect(k2.counter).toBe(42);
        a.expect(k2.period).toBeUndefined();

        const k3 = otp.keyURIParse("otpauth://totp/Example%3A%20%20user?secret=GEZDGNBVGY3TQOJQ");
        a.expect(k3.issuer).toBe("Example");
        a.expect(k3.account).toBe("user");
    });

    t.it("throws TypeError on non-string and SyntaxError on malformed URIs, issuer mismatch, missing counter, or duplicates", (a) => {
        verify.rejectsAll(a, (u) => otp.keyURIParse(u), [123, null, undefined, {}], TypeError);
        verify.rejectsAll(a, (u) => otp.keyURIParse(u), [
            "",
            "http://totp/user?secret=GEZDGNBVGY3TQOJQ",
            "otpauth://unknown/user?secret=GEZDGNBVGY3TQOJQ",
            "otpauth://totp/a:b:c?secret=GEZDGNBVGY3TQOJQ",
            "otpauth://totp/Acme:user?secret=GEZDGNBVGY3TQOJQ&issuer=Other",
            "otpauth://totp/user",
            "otpauth://totp/user?secret=!!!",
            "otpauth://totp/user?secret=GEZDGNBVGY3TQOJQ&digits=7",
            "otpauth://totp/user?secret=GEZDGNBVGY3TQOJQ&period=0",
            "otpauth://hotp/user?secret=GEZDGNBVGY3TQOJQ",
            "otpauth://totp/user?secret=GEZDGNBVGY3TQOJQ&secret=GEZDGNBVGY3TQOJQ",
            "otpauth://totp/user%00?secret=GEZDGNBVGY3TQOJQ",
        ], SyntaxError);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => otp.keyURIParse(x));
        verify.prototypeIntegrity(a, () => {
            otp.keyURIParse("otpauth://totp/user?secret=GEZDGNBVGY3TQOJQ");
        });
    });
});

m.fn("keyURIBuild", (t) => {
    t.it("builds canonical otpauth:// URIs and roundtrips cleanly with keyURIParse", (a) => {
        const uriTotp = otp.keyURIBuild({
            type: "totp",
            issuer: "Acme Corp",
            account: "alice+dev@example.com",
            secret: SECRET_SHA1,
            algo: "sha256",
            digits: 8,
            period: 60,
        });
        a.expect(uriTotp).toStartWith("otpauth://totp/Acme%20Corp:alice%2Bdev%40example.com?");
        const parsedTotp = otp.keyURIParse(uriTotp);
        a.expect(parsedTotp.type).toBe("totp");
        a.expect(parsedTotp.issuer).toBe("Acme Corp");
        a.expect(parsedTotp.account).toBe("alice+dev@example.com");
        a.expect(new TextDecoder().decode(parsedTotp.secret)).toBe(SECRET_SHA1);
        a.expect(parsedTotp.algo).toBe("sha256");
        a.expect(parsedTotp.digits).toBe(8);
        a.expect(parsedTotp.period).toBe(60);

        const uriHotp = otp.keyURIBuild({
            type: "hotp",
            account: "bob",
            secret: new Uint8Array([1, 2, 3, 4, 5]),
            counter: 7,
        });
        const parsedHotp = otp.keyURIParse(uriHotp);
        a.expect(parsedHotp.type).toBe("hotp");
        a.expect(parsedHotp.account).toBe("bob");
        a.expect(parsedHotp.counter).toBe(7);
        a.expect(parsedHotp.digits).toBe(6);
        a.expect(parsedHotp.algo).toBe("sha1");
    });

    t.it("rejects missing/mistyped fields, unknown keys, empty secret, digits 7, colon/CTL in names, and mismatched period/counter", (a) => {
        verify.rejectsAll(a, (k) => otp.keyURIBuild(k), [
            null,
            {},
            { account: "a", secret: SECRET_SHA1, unknownKey: 1 },
            { account: 123, secret: SECRET_SHA1 },
            { type: "totp", account: "a", secret: SECRET_SHA1, counter: 1 },
            { type: "hotp", account: "a", secret: SECRET_SHA1, period: 30 },
        ], TypeError);
        verify.rejectsAll(a, (k) => otp.keyURIBuild(k), [
            { account: "a", secret: new Uint8Array(0) },
            { account: "a", secret: SECRET_SHA1, digits: 7 },
            { account: "", secret: SECRET_SHA1 },
            { account: "a:b", secret: SECRET_SHA1 },
            { account: "a", issuer: "x:y", secret: SECRET_SHA1 },
            { account: "a\nb", secret: SECRET_SHA1 },
        ], RangeError);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => otp.keyURIBuild(x));
        verify.prototypeIntegrity(a, () => {
            otp.keyURIBuild({ account: "alice", secret: SECRET_SHA1 });
        });
    });
});

m.fn("enroll", (t) => {
    t.it("enrolls a user with CSPRNG secret, matches QREncode/QRToString, and supports dyna.qr=false and explicit secret", (a) => {
        const res = otp.enroll({
            account: "alice@example.com",
            issuer: "DynaApp",
            secretBytes: 20,
            algo: "sha1",
            digits: 6,
            period: 30,
            qr: { ecc: "M" },
        });
        a.expect(res.secret).toBeInstanceOf(Uint8Array);
        a.expect(res.secret).toHaveLength(20);
        a.expect(res.secretBase32).toBeTypeOf("string");
        a.expect(res.uri).toStartWith("otpauth://totp/DynaApp:alice%40example.com?");
        a.expect(res.qr).toEqual(qrEncode(res.uri, { ecc: "M" }));
        a.expect(res.qrText).toBe(qrToString(res.uri, { ecc: "M" }));

        const parsed = otp.keyURIParse(res.uri);
        a.expect(parsed.secret).toEqual(res.secret);

        const noQr = otp.enroll({
            account: "bob@example.com",
            secret: SECRET_SHA1,
            dyna: { qr: false },
        });
        a.expect(noQr.qr).toBeUndefined();
        a.expect(noQr.qrText).toBeUndefined();
        a.expect(new TextDecoder().decode(noQr.secret)).toBe(SECRET_SHA1);
        a.expect(otp.totpGenerate(noQr.secret, { atSec: 0 })).toBe(RFC4226_VECTORS[0]);
    });

    t.it("rejects both secret and secretBytes, out-of-range secret lengths, and unknown keys", (a) => {
        verify.rejectsAll(a, (opts) => otp.enroll(opts), [
            null,
            { account: "a", secret: SECRET_SHA1, secretBytes: 20 },
            { account: "a", unknownKey: true },
            { account: "a", dyna: { unknownMeta: true } },
            { account: "a", secret: "too-short" },
            { account: "a", secretBytes: 15 },
            { account: "a", secretBytes: 65 },
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => otp.enroll(x));
        verify.prototypeIntegrity(a, () => {
            otp.enroll({ account: "alice", dyna: { qr: false } });
        });
    });
});

m.fn("throttle", (t) => {
    t.it("implements RFC 4226 section 7.3 linear delay and lockout threshold with lockoutAfter=0 disable", (a) => {
        const r0 = otp.throttle(0, undefined, { atSec: 1000 });
        a.expect(r0).toEqual({ allowed: true, locked: false, retryAtSec: 0 });

        const rBlocked = otp.throttle(3, 1000, { atSec: 1010, stepSec: 5, lockoutAfter: 10 });
        a.expect(rBlocked).toEqual({ allowed: false, locked: false, retryAtSec: 1015 });

        const rAllowed = otp.throttle(3, 1000, { atSec: 1015, stepSec: 5, lockoutAfter: 10 });
        a.expect(rAllowed).toEqual({ allowed: true, locked: false, retryAtSec: 1015 });

        const rLocked = otp.throttle(10, 1000, { atSec: 2000, stepSec: 5, lockoutAfter: 10 });
        a.expect(rLocked).toEqual({ allowed: false, locked: true, retryAtSec: Infinity });

        const rNoLockout = otp.throttle(10, 1000, { atSec: 2000, stepSec: 5, lockoutAfter: 0 });
        a.expect(rNoLockout).toEqual({ allowed: true, locked: false, retryAtSec: 1050 });
    });

    t.it("rejects missing lastFailureSec when failures > 0, negative failures, bad stepSec, and unknown keys", (a) => {
        verify.rejectsAll(a, (args) => otp.throttle(...args), [
            [-1, 1000],
            [1],
            [1, 1000, null],
            [1, 1000, { stepSec: -1 }],
            [1, 1000, { stepSec: 86401 }],
            [1, 1000, { lockoutAfter: -1 }],
            [1, 1000, { unknownKey: 1 }],
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => otp.throttle(x, 1000, { atSec: 1000 }));
        verify.hostileArgs(a, (x) => otp.throttle(1, x, { atSec: 1000 }));
        verify.hostileArgs(a, (x) => otp.throttle(1, 1000, x));
        verify.prototypeIntegrity(a, () => {
            otp.throttle(0, undefined, { atSec: 1000 });
        });
    });
});

m.run();

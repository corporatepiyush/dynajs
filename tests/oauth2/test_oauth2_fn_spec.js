// covers: contract dyna:oauth2.* -- function-level spec for PKCE, state, JWT, scope, bearer, redirect, auth/token
import * as oauth2 from "dyna:oauth2";
import * as crypto from "dyna:crypto";
import { base64URLEncode } from "dyna:encoding";
import { App } from "dyna:http";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:oauth2");

const RFC7636_VERIFIER = "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk";
const RFC7636_CHALLENGE_S256 = "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM";

function b64uJson(obj) {
    return base64URLEncode(new TextEncoder().encode(JSON.stringify(obj)));
}

function makeRawHs256Jwt(payloadJson, key) {
    const header = b64uJson({ alg: "HS256", typ: "JWT" });
    const body = base64URLEncode(new TextEncoder().encode(payloadJson));
    const signingInput = header + "." + body;
    const sig = base64URLEncode(crypto.hmac("sha256", key, signingInput));
    return signingInput + "." + sig;
}

m.fn("generateCodeVerifier", (t) => {
    t.it("generates 43-char RFC 7636 unreserved CSPRNG verifiers that are unique", (a) => {
        const seen = new Set();
        for (let i = 0; i < 16; i++) {
            const v = oauth2.generateCodeVerifier();
            a.expect(v).toBeTypeOf("string");
            a.expect(v).toHaveLength(43);
            a.expect(oauth2.isValidCodeVerifier(v)).toBe(true);
            a.expect(/^[A-Za-z0-9\-._~]{43,128}$/.test(v)).toBe(true);
            seen.add(v);
        }
        a.expect(seen.size).toBe(16);
    });

    t.it("preserves prototype integrity", (a) => {
        verify.prototypeIntegrity(a, () => {
            oauth2.generateCodeVerifier();
        });
    });
});

m.fn("isValidCodeVerifier", (t) => {
    t.it("accepts 43..128 unreserved chars and rejects length/char/type violations", (a) => {
        a.expect(oauth2.isValidCodeVerifier(RFC7636_VERIFIER)).toBe(true);
        a.expect(oauth2.isValidCodeVerifier("a".repeat(43))).toBe(true);
        a.expect(oauth2.isValidCodeVerifier("Z".repeat(128))).toBe(true);
        a.expect(oauth2.isValidCodeVerifier("A-Z.a_z~0123456789".repeat(3))).toBe(true);

        a.expect(oauth2.isValidCodeVerifier("")).toBe(false);
        a.expect(oauth2.isValidCodeVerifier("a".repeat(42))).toBe(false);
        a.expect(oauth2.isValidCodeVerifier("a".repeat(129))).toBe(false);
        a.expect(oauth2.isValidCodeVerifier("a".repeat(42) + "+")).toBe(false);
        a.expect(oauth2.isValidCodeVerifier("a".repeat(42) + "/")).toBe(false);
        a.expect(oauth2.isValidCodeVerifier("a".repeat(42) + "=")).toBe(false);
        a.expect(oauth2.isValidCodeVerifier("a".repeat(42) + " ")).toBe(false);
        a.expect(oauth2.isValidCodeVerifier("a".repeat(42) + "\0")).toBe(false);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.isValidCodeVerifier(x));
        verify.prototypeIntegrity(a, () => {
            oauth2.isValidCodeVerifier(RFC7636_VERIFIER);
        });
    });
});

m.fn("generateCodeChallenge", (t) => {
    t.it("matches RFC 7636 Appendix B S256 vector, defaults to S256, and supports plain", (a) => {
        a.expect(oauth2.generateCodeChallenge(RFC7636_VERIFIER)).toBe(RFC7636_CHALLENGE_S256);
        a.expect(oauth2.generateCodeChallenge(RFC7636_VERIFIER, "S256")).toBe(RFC7636_CHALLENGE_S256);
        a.expect(oauth2.generateCodeChallenge(RFC7636_VERIFIER, "plain")).toBe(RFC7636_VERIFIER);
    });

    t.it("rejects invalid verifiers, invalid methods, and NUL in method with TypeError", (a) => {
        verify.rejectsAll(a, (bad) => oauth2.generateCodeChallenge(bad, "S256"), [
            "",
            "short",
            "a".repeat(42),
            "a".repeat(129),
            "a".repeat(42) + "!",
            123,
            null,
        ]);
        verify.rejectsAll(a, (method) => oauth2.generateCodeChallenge(RFC7636_VERIFIER, method), [
            "s256",
            "PLAIN",
            "SHA256",
            "",
            "S256\0",
            "plain\0",
        ], TypeError);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.generateCodeChallenge(x));
        verify.hostileArgs(a, (x) => oauth2.generateCodeChallenge(RFC7636_VERIFIER, x));
        verify.prototypeIntegrity(a, () => {
            oauth2.generateCodeChallenge(RFC7636_VERIFIER, "S256");
        });
    });
});

m.fn("verifyCodeChallenge", (t) => {
    t.it("verifies RFC 7636 S256 and plain challenges and rejects mismatches", (a) => {
        a.expect(oauth2.verifyCodeChallenge(RFC7636_VERIFIER, RFC7636_CHALLENGE_S256, "S256")).toBe(true);
        a.expect(oauth2.verifyCodeChallenge(RFC7636_VERIFIER, RFC7636_VERIFIER, "plain")).toBe(true);

        const wrongChallenge = "A" + RFC7636_CHALLENGE_S256.slice(1);
        a.expect(oauth2.verifyCodeChallenge(RFC7636_VERIFIER, wrongChallenge, "S256")).toBe(false);
        a.expect(oauth2.verifyCodeChallenge(RFC7636_VERIFIER, RFC7636_CHALLENGE_S256, "plain")).toBe(false);
        a.expect(oauth2.verifyCodeChallenge("short", RFC7636_CHALLENGE_S256, "S256")).toBe(false);
    });

    t.it("rejects unknown or NUL-bearing method with TypeError", (a) => {
        verify.rejectsAll(a, (method) => oauth2.verifyCodeChallenge(RFC7636_VERIFIER, RFC7636_CHALLENGE_S256, method), [
            "s256",
            "none",
            "",
            "S256\0",
            "plain\0",
            42,
            null,
            undefined,
        ], TypeError);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.verifyCodeChallenge(x, RFC7636_CHALLENGE_S256, "S256"));
        verify.hostileArgs(a, (x) => oauth2.verifyCodeChallenge(RFC7636_VERIFIER, x, "S256"));
        verify.hostileArgs(a, (x) => oauth2.verifyCodeChallenge(RFC7636_VERIFIER, RFC7636_CHALLENGE_S256, x));
        verify.prototypeIntegrity(a, () => {
            oauth2.verifyCodeChallenge(RFC7636_VERIFIER, RFC7636_CHALLENGE_S256, "S256");
        });
    });
});

m.fn("generateState", (t) => {
    t.it("generates base64url state with default 32 bytes (43 chars) and custom byte lengths", (a) => {
        const s1 = oauth2.generateState();
        const s2 = oauth2.generateState();
        a.expect(s1).toHaveLength(43);
        a.expect(/^[A-Za-z0-9\-_]+$/.test(s1)).toBe(true);
        a.expect(s1).not.toBe(s2);

        const s1b = oauth2.generateState(1);
        a.expect(s1b).toHaveLength(2);
        const s256 = oauth2.generateState(256);
        a.expect(s256).toHaveLength(342);
    });

    t.it("rejects out-of-range byte lengths (outside 1..256)", (a) => {
        verify.rejectsAll(a, (n) => oauth2.generateState(n), [
            0,
            -1,
            257,
            1025,
            NaN,
            Infinity,
            null,
        ], RangeError);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.generateState(x));
        verify.prototypeIntegrity(a, () => {
            oauth2.generateState(32);
        });
    });
});

m.fn("secureCompare", (t) => {
    t.it("compares UTF-8 strings and raw byte views in constant time", (a) => {
        a.expect(oauth2.secureCompare("secret-token", "secret-token")).toBe(true);
        a.expect(oauth2.secureCompare("secret-token", "secret-tokeN")).toBe(false);
        a.expect(oauth2.secureCompare("short", "longer")).toBe(false);
        a.expect(oauth2.secureCompare("", "")).toBe(true);

        const b1 = new Uint8Array([1, 2, 3, 4]);
        const b2 = new Uint8Array([1, 2, 3, 4]);
        const b3 = new Uint8Array([1, 2, 3, 5]);
        a.expect(oauth2.secureCompare(b1, b2)).toBe(true);
        a.expect(oauth2.secureCompare(b1, b3)).toBe(false);
        a.expect(oauth2.secureCompare("ABCD", new Uint8Array([65, 66, 67, 68]))).toBe(true);
        a.expect(oauth2.secureCompare("a\0b", "a\0b")).toBe(true);
        a.expect(oauth2.secureCompare("a\0b", "a\0c")).toBe(false);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.secureCompare(x, "abc"));
        verify.hostileArgs(a, (x) => oauth2.secureCompare("abc", x));
        verify.prototypeIntegrity(a, () => {
            oauth2.secureCompare("a", "a");
        });
    });
});

m.fn("buildClientAuthHeader", (t) => {
    t.it("encodes RFC 6749 section 2.3.1 Basic header with form-encoded id and secret", (a) => {
        const hdr = oauth2.buildClientAuthHeader("s6BhdRkqt3", "7Fjfp0ZBr1KtDRbnfVdmIw");
        a.expect(hdr).toBe("Basic " + btoa("s6BhdRkqt3:7Fjfp0ZBr1KtDRbnfVdmIw"));

        const special = oauth2.buildClientAuthHeader("my:id +1", "sec/ret=2&3");
        const decoded = atob(special.slice("Basic ".length));
        a.expect(special.startsWith("Basic ")).toBe(true);
        a.expect(decoded).toBe("my%3Aid+%2B1:sec%2Fret%3D2%263");

        const noSecret = oauth2.buildClientAuthHeader("public-client");
        a.expect(atob(noSecret.slice("Basic ".length))).toBe("public-client:");
    });

    t.it("rejects missing clientId and control characters in id or secret", (a) => {
        a.expect(() => oauth2.buildClientAuthHeader()).toThrow(TypeError);
        verify.rejectsAll(a, (id) => oauth2.buildClientAuthHeader(id, "sec"), [
            "bad\nid",
            "bad\rid",
            "bad\0id",
        ]);
        verify.rejectsAll(a, (sec) => oauth2.buildClientAuthHeader("cid", sec), [
            "bad\nsec",
            "bad\rsec",
            "bad\0sec",
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.buildClientAuthHeader(x, "sec"));
        verify.hostileArgs(a, (x) => oauth2.buildClientAuthHeader("cid", x));
        verify.prototypeIntegrity(a, () => {
            oauth2.buildClientAuthHeader("cid", "sec");
        });
    });
});

m.fn("verifyJWT", (t) => {
    t.it("verifies HS256/HS384/HS512 JWTs and enforces aud, iss, requiredScope, exp, nbf, clockSkewSec, and requireExp", (a) => {
        const key = new TextEncoder().encode("test-secret-key-32-bytes-0123456");
        const futureExp = 4102444800;
        const pastNbf = 1600000000;
        const pastExp = 1600000000;
        const futureNbf = 4102444800;

        for (const alg of ["HS256", "HS384", "HS512"]) {
            const tok = crypto.jwtSign({
                sub: "user-1",
                aud: "https://api.example.com",
                iss: "https://auth.example.com",
                exp: futureExp,
                nbf: pastNbf,
                scope: "openid profile read",
            }, key, { alg });
            const payload = oauth2.verifyJWT(tok, key, {
                algorithms: [alg],
                aud: "https://api.example.com",
                iss: "https://auth.example.com",
                requiredScope: ["openid", "read"],
                clockSkewSec: 30,
                requireExp: true,
            });
            a.expect(payload.sub).toBe("user-1");
            a.expect(payload.iss).toBe("https://auth.example.com");
            a.expect(() => oauth2.verifyJWT(tok, key, { algorithms: [alg === "HS256" ? "HS512" : "HS256"] })).toThrow();
        }

        const audArrTok = crypto.jwtSign({
            sub: "u2",
            aud: ["https://a.example.com", "https://b.example.com"],
            exp: futureExp,
        }, key, { alg: "HS256" });
        a.expect(oauth2.verifyJWT(audArrTok, key, { algorithms: ["HS256"], aud: "https://b.example.com" }).sub).toBe("u2");
        a.expect(oauth2.verifyJWT(audArrTok, key, { algorithms: ["HS256"], aud: ["https://c.example.com", "https://a.example.com"] }).sub).toBe("u2");
        a.expect(() => oauth2.verifyJWT(audArrTok, key, { algorithms: ["HS256"], aud: "https://z.example.com" })).toThrow();

        const noExpTok = crypto.jwtSign({ sub: "no-exp" }, key, { alg: "HS256" });
        a.expect(oauth2.verifyJWT(noExpTok, key, { algorithms: ["HS256"] }).sub).toBe("no-exp");
        a.expect(() => oauth2.verifyJWT(noExpTok, key, { algorithms: ["HS256"], requireExp: true })).toThrow();

        const expTok = crypto.jwtSign({ sub: "u", exp: pastExp }, key, { alg: "HS256" });
        a.expect(() => oauth2.verifyJWT(expTok, key, { algorithms: ["HS256"] })).toThrow();

        const nbfTok = crypto.jwtSign({ sub: "u", nbf: futureNbf }, key, { alg: "HS256" });
        a.expect(() => oauth2.verifyJWT(nbfTok, key, { algorithms: ["HS256"] })).toThrow();

        const noneTok = b64uJson({ alg: "none", typ: "JWT" }) + "." + b64uJson({ sub: "admin" }) + ".";
        a.expect(() => oauth2.verifyJWT(noneTok, key, { algorithms: ["none"] })).toThrow();
        a.expect(() => oauth2.verifyJWT(noneTok, key, { algorithms: ["HS256"] })).toThrow();

        const infExpTok = makeRawHs256Jwt('{"sub":"u1","exp":1e400}', key);
        a.expect(() => oauth2.verifyJWT(infExpTok, key, { algorithms: ["HS256"] })).toThrow();
        const negInfNbfTok = makeRawHs256Jwt('{"sub":"u1","nbf":-1e400}', key);
        a.expect(() => oauth2.verifyJWT(negInfNbfTok, key, { algorithms: ["HS256"] })).toThrow();

        const validTok = crypto.jwtSign({ sub: "u1", exp: futureExp }, key, { alg: "HS256" });
        const wrongKey = new TextEncoder().encode("wrong-secret-key-32-bytes-999999");
        a.expect(() => oauth2.verifyJWT(validTok, wrongKey, { algorithms: ["HS256"] })).toThrow();

        verify.rejectsAll(a, (opts) => oauth2.verifyJWT(validTok, key, opts), [
            {},
            { algorithms: [] },
            { algorithms: ["HS256"], clockSkewSec: -1 },
            { algorithms: ["HS256"], clockSkewSec: 301 },
            { algorithms: ["HS256"], requiredScope: "read" },
            { algorithms: ["HS256"], unknownOption: true },
            null,
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        const key = new TextEncoder().encode("test-secret-key-32-bytes-0123456");
        const tok = crypto.jwtSign({ sub: "u1", exp: 4102444800 }, key, { alg: "HS256" });
        verify.hostileArgs(a, (x) => oauth2.verifyJWT(x, key, { algorithms: ["HS256"] }));
        verify.hostileArgs(a, (x) => oauth2.verifyJWT(tok, x, { algorithms: ["HS256"] }));
        verify.hostileArgs(a, (x) => oauth2.verifyJWT(tok, key, x));
        verify.prototypeIntegrity(a, () => {
            oauth2.verifyJWT(tok, key, { algorithms: ["HS256"] });
        });
    });
});

m.fn("parseScope", (t) => {
    t.it("parses RFC 6749 Appendix A.4 space-delimited NQCHAR scope tokens", (a) => {
        a.expect(oauth2.parseScope("openid profile email")).toEqual(["openid", "profile", "email"]);
        a.expect(oauth2.parseScope("read:users")).toEqual(["read:users"]);
        a.expect(oauth2.parseScope("")).toEqual([]);
    });

    t.it("rejects invalid scope characters, leading/trailing/double spaces, CTLs, and non-ASCII", (a) => {
        verify.rejectsAll(a, (s) => oauth2.parseScope(s), [
            " read",
            "read ",
            "read  write",
            'read "write"',
            "read\\write",
            "read\twrite",
            "read\nwrite",
            "read\0write",
            "café",
            123,
            null,
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.parseScope(x));
        verify.prototypeIntegrity(a, () => {
            oauth2.parseScope("read write");
        });
    });
});

m.fn("formatScope", (t) => {
    t.it("joins valid scope tokens with single spaces and roundtrips with parseScope", (a) => {
        a.expect(oauth2.formatScope(["openid", "profile", "email"])).toBe("openid profile email");
        a.expect(oauth2.formatScope([])).toBe("");
        a.expect(oauth2.parseScope(oauth2.formatScope(["a:1", "b.2", "c-3"]))).toEqual(["a:1", "b.2", "c-3"]);
    });

    t.it("rejects empty tokens, embedded spaces, invalid chars, and non-string items", (a) => {
        verify.rejectsAll(a, (arr) => oauth2.formatScope(arr), [
            [""],
            ["read write"],
            ['bad"tok'],
            ["bad\\tok"],
            ["bad\ntok"],
            ["bad\0tok"],
            [123],
            "read",
            null,
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.formatScope(x));
        verify.prototypeIntegrity(a, () => {
            oauth2.formatScope(["read", "write"]);
        });
    });
});

m.fn("buildBearerHeader", (t) => {
    t.it("builds RFC 6750 Authorization Bearer headers for valid b64tokens", (a) => {
        a.expect(oauth2.buildBearerHeader("mF_9.B5f-4.1JqM")).toBe("Bearer mF_9.B5f-4.1JqM");
        a.expect(oauth2.buildBearerHeader("abc123+/==")).toBe("Bearer abc123+/==");
    });

    t.it("rejects invalid b64tokens", (a) => {
        verify.rejectsAll(a, (tok) => oauth2.buildBearerHeader(tok), [
            "",
            "has space",
            "has\r\nheader: evil",
            "=leading",
            "abc=def",
            "tok\0en",
            123,
            null,
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.buildBearerHeader(x));
        verify.prototypeIntegrity(a, () => {
            oauth2.buildBearerHeader("mF_9.B5f-4.1JqM");
        });
    });
});

m.fn("parseBearerHeader", (t) => {
    t.it("extracts Bearer tokens case-insensitively and returns null for non-Bearer or malformed headers", (a) => {
        a.expect(oauth2.parseBearerHeader("Bearer mF_9.B5f-4.1JqM")).toBe("mF_9.B5f-4.1JqM");
        a.expect(oauth2.parseBearerHeader("bearer abcDEF123==")).toBe("abcDEF123==");
        a.expect(oauth2.parseBearerHeader("BEARER   token.1-2_3~4")).toBe("token.1-2_3~4");
        a.expect(oauth2.parseBearerHeader("Basic dXNlcjpwYXNz")).toBeNull();
        a.expect(oauth2.parseBearerHeader("Bearer ")).toBeNull();
        a.expect(oauth2.parseBearerHeader("Bearer bad token")).toBeNull();
        a.expect(oauth2.parseBearerHeader("")).toBeNull();
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.parseBearerHeader(x));
        verify.prototypeIntegrity(a, () => {
            oauth2.parseBearerHeader("Bearer abc");
        });
    });
});

m.fn("parseBearerFromRequest", (t) => {
    t.it("extracts token from Authorization header case-insensitively and gates query/body behind allowQuery/allowBody", (a) => {
        a.expect(oauth2.parseBearerFromRequest({ headers: { authorization: "Bearer hdrTok" } })).toBe("hdrTok");
        a.expect(oauth2.parseBearerFromRequest({ headers: { AUTHORIZATION: "Bearer upperTok" } })).toBe("upperTok");
        a.expect(oauth2.parseBearerFromRequest({ headers: { "x-authorization": "Bearer ignored" } })).toBeNull();

        a.expect(oauth2.parseBearerFromRequest({ headers: {}, query: "access_token=qTok" })).toBeNull();
        a.expect(oauth2.parseBearerFromRequest({ headers: {}, query: "access_token=qTok", allowQuery: false })).toBeNull();
        a.expect(oauth2.parseBearerFromRequest({ headers: {}, query: "?foo=1&access_token=qTok", allowQuery: true })).toBe("qTok");

        a.expect(oauth2.parseBearerFromRequest({ headers: {}, body: "access_token=bTok" })).toBeNull();
        a.expect(oauth2.parseBearerFromRequest({ headers: {}, body: "access_token=bTok", allowBody: true })).toBe("bTok");

        a.expect(() => oauth2.parseBearerFromRequest({
            headers: { authorization: "Bearer hdrWins" },
            query: "access_token=qLose",
            allowQuery: true,
        })).toThrow();
        a.expect(() => oauth2.parseBearerFromRequest({
            headers: { authorization: "Bearer hdrWins" },
            body: "access_token=bLose",
            allowBody: true,
        })).toThrow();
    });

    t.it("rejects non-object request bags and multiple simultaneous token methods", (a) => {
        verify.rejectsAll(a, (req) => oauth2.parseBearerFromRequest(req), [
            null,
            "not-an-object",
            123,
            { headers: { authorization: "Bearer a" }, query: "access_token=b", allowQuery: true },
            { headers: { authorization: "Bearer a" }, body: "access_token=b", allowBody: true },
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.parseBearerFromRequest(x));
        verify.prototypeIntegrity(a, () => {
            oauth2.parseBearerFromRequest({ headers: { authorization: "Bearer ok" } });
        });
    });
});

m.fn("isValidBearerToken", (t) => {
    t.it("validates RFC 6750 b64token and enforces strict padding and 4096-byte cap", (a) => {
        a.expect(oauth2.isValidBearerToken("mF_9.B5f-4.1JqM")).toBe(true);
        a.expect(oauth2.isValidBearerToken("abc===")).toBe(true);
        a.expect(oauth2.isValidBearerToken("abc===", { strict: true })).toBe(false);
        a.expect(oauth2.isValidBearerToken("abc==", { strict: true })).toBe(true);

        const tok4096 = "a".repeat(4096);
        const tok4097 = "a".repeat(4097);
        a.expect(oauth2.isValidBearerToken(tok4096, { strict: true })).toBe(true);
        a.expect(oauth2.isValidBearerToken(tok4097, { strict: false })).toBe(true);
        a.expect(oauth2.isValidBearerToken(tok4097, { strict: true })).toBe(false);

        a.expect(oauth2.isValidBearerToken("")).toBe(false);
        a.expect(oauth2.isValidBearerToken("==")).toBe(false);
        a.expect(oauth2.isValidBearerToken("a=b")).toBe(false);
        a.expect(oauth2.isValidBearerToken("a b")).toBe(false);
        a.expect(oauth2.isValidBearerToken("a\0b")).toBe(false);

        a.expect(() => oauth2.isValidBearerToken("abc", { unknownKey: 1 })).toThrow(TypeError);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.isValidBearerToken(x));
        verify.hostileArgs(a, (x) => oauth2.isValidBearerToken("abc", x));
        verify.prototypeIntegrity(a, () => {
            oauth2.isValidBearerToken("abc", { strict: true });
        });
    });
});

m.fn("buildWWWAuthenticate", (t) => {
    t.it("formats RFC 6750 Bearer challenge with camelCase and snake_case aliases and strict mode", (a) => {
        const h1 = oauth2.buildWWWAuthenticate({
            realm: "example",
            error: "invalid_token",
            errorDescription: "The access token expired",
            errorUri: "https://example.com/errors/expired",
            scope: "read write",
        });
        a.expect(h1).toStartWith("Bearer ");
        a.expect(h1).toContain('realm="example"');
        a.expect(h1).toContain('error="invalid_token"');
        a.expect(h1).toContain('error_description="The access token expired"');
        a.expect(h1).toContain('error_uri="https://example.com/errors/expired"');
        a.expect(h1).toContain('scope="read write"');

        const h2 = oauth2.buildWWWAuthenticate({
            error: "insufficient_scope",
            error_description: "Needs admin",
            error_uri: "https://example.com/scope",
            strict: true,
        });
        a.expect(h2).toContain('error="insufficient_scope"');
        a.expect(h2).toContain('error_description="Needs admin"');
        a.expect(h2).toContain('error_uri="https://example.com/scope"');
    });

    t.it("rejects missing/invalid error, header injection, strict violations, and unknown option keys", (a) => {
        verify.rejectsAll(a, (opts) => oauth2.buildWWWAuthenticate(opts), [
            {},
            { error: "" },
            { error: 'bad"quote' },
            { error: "bad\r\nline" },
            { error: "a".repeat(65), strict: true },
            { error: "has space", strict: true },
            { error: "invalid_token", errorUri: "https://example.com/has space" },
            { error: "invalid_token", realm: "bad\nrealm" },
            { error: "invalid_token", unknownOpt: "x" },
            null,
        ], TypeError);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.buildWWWAuthenticate(x));
        verify.prototypeIntegrity(a, () => {
            oauth2.buildWWWAuthenticate({ error: "invalid_token" });
        });
    });
});

m.fn("isValidRedirectUri", (t) => {
    t.it("matches exact URIs and allows RFC 8252 loopback port variation only", (a) => {
        const reg = [
            "https://client.example.com/callback",
            "http://127.0.0.1/cb",
            "http://[::1]/cb",
        ];
        a.expect(oauth2.isValidRedirectUri("https://client.example.com/callback", reg)).toBe(true);
        a.expect(oauth2.isValidRedirectUri("https://client.example.com/callback?extra=1", reg)).toBe(false);
        a.expect(oauth2.isValidRedirectUri("https://client.example.com/callback#frag", reg)).toBe(false);
        a.expect(oauth2.isValidRedirectUri("https://client.example.com:8443/callback", reg)).toBe(false);

        a.expect(oauth2.isValidRedirectUri("http://127.0.0.1:49152/cb", reg)).toBe(true);
        a.expect(oauth2.isValidRedirectUri("http://[::1]:54321/cb", reg)).toBe(true);
        a.expect(oauth2.isValidRedirectUri("http://127.0.0.1:49152/other", reg)).toBe(false);
        a.expect(oauth2.isValidRedirectUri("https://127.0.0.1:49152/cb", reg)).toBe(false);
    });

    t.it("validates every registered entry is a string even after an earlier match", (a) => {
        a.expect(() => oauth2.isValidRedirectUri("https://a.example/cb", ["https://a.example/cb", 42])).toThrow(TypeError);
        verify.rejectsAll(a, (bad) => oauth2.isValidRedirectUri("https://a.example/cb", bad), [
            "https://a.example/cb",
            null,
            [null],
        ], TypeError);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.isValidRedirectUri(x, ["https://a.example/cb"]));
        verify.hostileArgs(a, (x) => oauth2.isValidRedirectUri("https://a.example/cb", x));
        verify.prototypeIntegrity(a, () => {
            oauth2.isValidRedirectUri("https://a.example/cb", ["https://a.example/cb"]);
        });
    });
});

m.fn("buildAuthorizationUrl", (t) => {
    t.it("builds authorization URL with PKCE S256, auto-generated state, extraParams, allowPlain, and allowInsecure", (a) => {
        const ch = oauth2.generateCodeChallenge(RFC7636_VERIFIER, "S256");
        const r = oauth2.buildAuthorizationUrl({
            authorizationEndpoint: "https://auth.example.com/authorize",
            clientId: "client-123",
            redirectUri: "https://app.example.com/cb",
            responseType: "code",
            scope: "openid profile",
            state: "csrf-state-1",
            codeChallenge: ch,
            codeChallengeMethod: "S256",
            extraParams: { prompt: "consent", client_id: "ignored-collision" },
        });
        a.expect(r.state).toBe("csrf-state-1");
        const parsed = new URL(r.url);
        a.expect(parsed.origin + parsed.pathname).toBe("https://auth.example.com/authorize");
        a.expect(parsed.searchParams.get("response_type")).toBe("code");
        a.expect(parsed.searchParams.get("client_id")).toBe("client-123");
        a.expect(parsed.searchParams.get("redirect_uri")).toBe("https://app.example.com/cb");
        a.expect(parsed.searchParams.get("scope")).toBe("openid profile");
        a.expect(parsed.searchParams.get("state")).toBe("csrf-state-1");
        a.expect(parsed.searchParams.get("code_challenge")).toBe(ch);
        a.expect(parsed.searchParams.get("code_challenge_method")).toBe("S256");
        a.expect(parsed.searchParams.get("prompt")).toBe("consent");

        const auto = oauth2.buildAuthorizationUrl({
            authorizationEndpoint: "http://127.0.0.1:8080/authorize",
            clientId: "cid",
            redirectUri: "http://127.0.0.1:9090/cb",
        });
        a.expect(auto.state).toHaveLength(43);

        const plain = oauth2.buildAuthorizationUrl({
            authorizationEndpoint: "http://auth.internal/authorize",
            clientId: "cid",
            redirectUri: "https://app.example.com/cb",
            codeChallenge: RFC7636_VERIFIER,
            codeChallengeMethod: "plain",
            allowPlain: true,
            allowInsecure: true,
        });
        a.expect(plain.url).toContain("code_challenge_method=plain");
        a.expect(plain.url).toStartWith("http://auth.internal/authorize?");
    });

    t.it("rejects insecure non-loopback endpoints, implicit flow, plain without allowPlain, CTLs, and unknown keys", (a) => {
        const base = {
            authorizationEndpoint: "https://auth.example.com/authorize",
            clientId: "cid",
            redirectUri: "https://app.example.com/cb",
        };
        verify.rejectsAll(a, (opts) => oauth2.buildAuthorizationUrl(opts), [
            { ...base, authorizationEndpoint: "http://auth.example.com/authorize" },
            { ...base, responseType: "token" },
            { ...base, codeChallenge: RFC7636_VERIFIER, codeChallengeMethod: "plain" },
            { ...base, codeChallenge: "short", codeChallengeMethod: "S256" },
            { ...base, state: "" },
            { ...base, scope: "read\nwrite" },
            { ...base, extraParams: { k: "v\r\n" } },
            { ...base, extraParams: { "k\0": "v" } },
            { ...base, extraParams: { k: 123 } },
            { ...base, unknownOption: true },
            null,
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.buildAuthorizationUrl(x));
        verify.prototypeIntegrity(a, () => {
            oauth2.buildAuthorizationUrl({
                authorizationEndpoint: "https://auth.example.com/authorize",
                clientId: "cid",
                redirectUri: "https://app.example.com/cb",
            });
        });
    });
});

m.fn("parseAuthorizationResponse", (t) => {
    t.it("parses code/state and error/errorDescription/errorUri responses from redirect query", (a) => {
        const ok = oauth2.parseAuthorizationResponse("https://app.example.com/cb?code=SplxlOBeZQQYbYS6WxSbIA&state=xyz");
        a.expect(ok.code).toBe("SplxlOBeZQQYbYS6WxSbIA");
        a.expect(ok.state).toBe("xyz");
        a.expect(ok.error).toBeUndefined();

        const err = oauth2.parseAuthorizationResponse(
            "https://app.example.com/cb?error=access_denied&error_description=User+denied&error_uri=https%3A%2F%2Fauth.example%2Ferr&state=xyz"
        );
        a.expect(err.error).toBe("access_denied");
        a.expect(err.errorDescription).toBe("User denied");
        a.expect(err.errorUri).toBe("https://auth.example/err");
        a.expect(err.state).toBe("xyz");
        const empty = oauth2.parseAuthorizationResponse("https://app.example.com/cb");
        a.expect(empty.code).toBeUndefined();
        a.expect(empty.error).toBeUndefined();
    });

    t.it("rejects implicit fragments, code+error together, duplicate params, and non-strings", (a) => {
        verify.rejectsAll(a, (u) => oauth2.parseAuthorizationResponse(u), [
            "https://app.example.com/cb#access_token=abc&token_type=bearer",
            "https://app.example.com/cb?code=123&error=access_denied",
            "https://app.example.com/cb?code=1&code=2",
            "https://app.example.com/cb?state=s1&state=s2",
            123,
            null,
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.parseAuthorizationResponse(x));
        verify.prototypeIntegrity(a, () => {
            oauth2.parseAuthorizationResponse("https://app.example.com/cb?code=abc&state=xyz");
        });
    });
});

m.fn("buildTokenRequestBody", (t) => {
    t.it("builds application/x-www-form-urlencoded token request body", (a) => {
        const body = oauth2.buildTokenRequestBody({
            grant_type: "authorization_code",
            code: "abc/123+456",
            redirect_uri: "https://app.example.com/cb",
            code_verifier: RFC7636_VERIFIER,
        });
        const sp = new URLSearchParams(body);
        a.expect(sp.get("grant_type")).toBe("authorization_code");
        a.expect(sp.get("code")).toBe("abc/123+456");
        a.expect(sp.get("redirect_uri")).toBe("https://app.example.com/cb");
        a.expect(sp.get("code_verifier")).toBe(RFC7636_VERIFIER);
    });

    t.it("rejects non-string values and non-object params", (a) => {
        verify.rejectsAll(a, (p) => oauth2.buildTokenRequestBody(p), [
            null,
            "grant_type=code",
            { grant_type: 123 },
            { grant_type: null },
        ], TypeError);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.buildTokenRequestBody(x));
        verify.prototypeIntegrity(a, () => {
            oauth2.buildTokenRequestBody({ grant_type: "client_credentials" });
        });
    });
});

m.fn("parseTokenResponse", (t) => {
    t.it("parses RFC 6749 Bearer token responses and preserves extra fields", (a) => {
        const tr = oauth2.parseTokenResponse(JSON.stringify({
            access_token: "2YotnFZFEjr1zCsicMWpAA",
            token_type: "Bearer",
            expires_in: 3600,
            refresh_token: "tGzv3JOkF0XG5Qx2TlKWIA",
            scope: "openid profile",
            id_token: "eyJ.eyJ.sig",
        }));
        a.expect(tr.access_token).toBe("2YotnFZFEjr1zCsicMWpAA");
        a.expect(tr.token_type).toBe("Bearer");
        a.expect(tr.expires_in).toBe(3600);
        a.expect(tr.refresh_token).toBe("tGzv3JOkF0XG5Qx2TlKWIA");
        a.expect(tr.scope).toBe("openid profile");
        a.expect(tr.id_token).toBe("eyJ.eyJ.sig");

        const lower = oauth2.parseTokenResponse(JSON.stringify({
            access_token: "mF_9.B5f-4.1JqM",
            token_type: "bearer",
        }));
        a.expect(lower.access_token).toBe("mF_9.B5f-4.1JqM");
    });

    t.it("rejects missing access_token, non-Bearer token_type, invalid b64token, and malformed JSON", (a) => {
        verify.rejectsAll(a, (body) => oauth2.parseTokenResponse(body), [
            "",
            "{not json",
            "[]",
            JSON.stringify({ token_type: "Bearer" }),
            JSON.stringify({ access_token: "abc", token_type: "MAC" }),
            JSON.stringify({ access_token: "has space", token_type: "Bearer" }),
            JSON.stringify({ access_token: "", token_type: "Bearer" }),
            123,
            null,
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => oauth2.parseTokenResponse(x));
        verify.prototypeIntegrity(a, () => {
            oauth2.parseTokenResponse('{"access_token":"abc","token_type":"Bearer"}');
        });
    });

    t.it("completes full OAuth2/OIDC PKCE S256 flow against a loopback 127.0.0.1:0 mock server", async (a) => {
        const jwtKey = new TextEncoder().encode("loopback-oidc-hmac-key-32-bytes!");
        const registeredRedirects = ["http://127.0.0.1/callback"];
        const codes = new Map();
        const app = new App({ host: "127.0.0.1", port: 0 });
        try {
            app.get("/authorize", (req) => {
                const clientId = req.query.client_id;
                const redirectUri = req.query.redirect_uri;
                const state = req.query.state;
                const challenge = req.query.code_challenge;
                const method = req.query.code_challenge_method;
                const scope = req.query.scope || "openid";
                if (!oauth2.isValidRedirectUri(redirectUri, registeredRedirects)) {
                    return { status: 400, body: "invalid_redirect_uri" };
                }
                const code = "authcode-" + oauth2.generateState(16);
                codes.set(code, { clientId, redirectUri, challenge, method, scope });
                const loc = `${redirectUri}?code=${encodeURIComponent(code)}&state=${encodeURIComponent(state)}`;
                return { status: 302, headers: { location: loc }, body: "" };
            });

            app.post("/token", (req) => {
                const auth = req.headers.authorization || req.headers.Authorization || "";
                const expectedAuth = oauth2.buildClientAuthHeader("demo-client", "demo-secret");
                if (!oauth2.secureCompare(auth, expectedAuth)) {
                    return { status: 401, body: JSON.stringify({ error: "invalid_client" }) };
                }
                const sp = new URLSearchParams(typeof req.body === "string" ? req.body : new TextDecoder().decode(req.body));
                const code = sp.get("code");
                const verifier = sp.get("code_verifier");
                const rec = codes.get(code);
                if (!rec || !oauth2.verifyCodeChallenge(verifier, rec.challenge, rec.method)) {
                    return { status: 400, body: JSON.stringify({ error: "invalid_grant" }) };
                }
                codes.delete(code);
                const accessToken = crypto.jwtSign({
                    sub: "alice",
                    iss: `http://127.0.0.1:${app.port}`,
                    aud: "demo-client",
                    scope: rec.scope,
                    exp: 4102444800,
                }, jwtKey, { alg: "HS256" });
                return {
                    status: 200,
                    contentType: "application/json",
                    body: JSON.stringify({
                        access_token: accessToken,
                        token_type: "Bearer",
                        expires_in: 3600,
                        scope: rec.scope,
                    }),
                };
            });

            app.get("/userinfo", (req) => {
                const tok = oauth2.parseBearerFromRequest({ headers: req.headers });
                if (!tok) {
                    return {
                        status: 401,
                        headers: {
                            "www-authenticate": oauth2.buildWWWAuthenticate({
                                realm: "userinfo",
                                error: "invalid_token",
                                errorDescription: "Missing bearer token",
                            }),
                        },
                        body: "",
                    };
                }
                const claims = oauth2.verifyJWT(tok, jwtKey, {
                    algorithms: ["HS256"],
                    iss: `http://127.0.0.1:${app.port}`,
                    aud: "demo-client",
                    requiredScope: ["openid", "profile"],
                    requireExp: true,
                });
                return {
                    status: 200,
                    contentType: "application/json",
                    body: JSON.stringify({ sub: claims.sub }),
                };
            });

            app.start();
            const baseUrl = `http://127.0.0.1:${app.port}`;
            const verifier = oauth2.generateCodeVerifier();
            const challenge = oauth2.generateCodeChallenge(verifier, "S256");
            const redirectUri = "http://127.0.0.1:49999/callback";
            const scope = oauth2.formatScope(["openid", "profile"]);

            const authz = oauth2.buildAuthorizationUrl({
                authorizationEndpoint: `${baseUrl}/authorize`,
                clientId: "demo-client",
                redirectUri,
                scope,
                codeChallenge: challenge,
                codeChallengeMethod: "S256",
            });

            const authResp = await fetch(authz.url, { redirect: "manual" });
            a.expect(authResp.status).toBe(302);
            const location = authResp.headers.get("location");
            const parsedRedirect = oauth2.parseAuthorizationResponse(location);
            a.expect(oauth2.secureCompare(parsedRedirect.state, authz.state)).toBe(true);
            a.expect(parsedRedirect.code).toBeTypeOf("string");

            const tokenBody = oauth2.buildTokenRequestBody({
                grant_type: "authorization_code",
                code: parsedRedirect.code,
                redirect_uri: redirectUri,
                code_verifier: verifier,
            });
            const tokenResp = await fetch(`${baseUrl}/token`, {
                method: "POST",
                headers: {
                    "content-type": "application/x-www-form-urlencoded",
                    authorization: oauth2.buildClientAuthHeader("demo-client", "demo-secret"),
                },
                body: tokenBody,
            });
            a.expect(tokenResp.status).toBe(200);
            const tokens = oauth2.parseTokenResponse(await tokenResp.text());
            a.expect(oauth2.isValidBearerToken(tokens.access_token, { strict: true })).toBe(true);

            const unauth = await fetch(`${baseUrl}/userinfo`);
            a.expect(unauth.status).toBe(401);
            a.expect(unauth.headers.get("www-authenticate")).toContain('error="invalid_token"');

            const userinfo = await fetch(`${baseUrl}/userinfo`, {
                headers: { authorization: oauth2.buildBearerHeader(tokens.access_token) },
            });
            a.expect(userinfo.status).toBe(200);
            const infoJson = await userinfo.json();
            a.expect(infoJson.sub).toBe("alice");
        } finally {
            app.close();
        }
    });
});

m.run();

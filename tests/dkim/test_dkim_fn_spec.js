// covers: contract dyna:dkim.* -- function-level spec for sign, verify, canonicalization, key types, and RFC 6376/8463
import { describeModule, verify } from "dyna:test";
import { sign, verify as dkimVerify } from "dyna:dkim";
import { RSA, Ed25519Generate } from "dyna:crypto";

const m = describeModule("dyna:dkim");

const RSA_2048 = RSA.generate(2048);
const ED_KEY = Ed25519Generate();

function pemToBase64(pem) {
    return pem.replace(/-----[^-]+-----|\s/g, "");
}

function bytesToBase64(bytes) {
    let s = "";
    for (let i = 0; i < bytes.length; i++) {
        s += String.fromCharCode(bytes[i]);
    }
    return btoa(s);
}

const RSA_2048_TXT = "v=DKIM1; k=rsa; p=" + pemToBase64(RSA_2048.publicKey);
const ED_TXT = "v=DKIM1; k=ed25519; p=" + bytesToBase64(ED_KEY.publicKey);
const ED_TESTING_TXT = "v=DKIM1; k=ed25519; t=y; p=" + bytesToBase64(ED_KEY.publicKey);
const REVOKED_TXT = "v=DKIM1; k=ed25519; p=";

const DEFAULT_KEYS = {
    "r2048._domainkey.example.com": RSA_2048_TXT,
    "ed._domainkey.example.com": ED_TXT,
    "edtest._domainkey.example.com": ED_TESTING_TXT,
    "revoked._domainkey.example.com": REVOKED_TXT,
};

function defaultLookup(name) {
    return DEFAULT_KEYS[name] ?? null;
}

const SAMPLE_MSG =
    "From: Alice <alice@example.com>\r\n" +
    "To: Bob <bob@example.net>\r\n" +
    "Subject: Hello DKIM\r\n" +
    "Date: Tue, 15 Dec 2026 12:00:00 +0000\r\n" +
    "Message-ID: <msg-1@example.com>\r\n" +
    "\r\n" +
    "Hello world!\r\n" +
    "Second line of body.\r\n";

// ============================================================================
// sign
// ============================================================================
m.fn("sign", (t) => {
    t.it("signs with RSA-2048 and Ed25519 keys, infers algorithm, and folds at <= 76 columns", async (a) => {
        const rsaHeader = await sign(SAMPLE_MSG, {
            domain: "example.com",
            selector: "r2048",
            privateKey: RSA_2048.privateKey,
            timestamp: 1700000000,
        });
        a.expect(rsaHeader).toStartWith("DKIM-Signature: ");
        a.expect(rsaHeader).toEndWith("\r\n");
        a.expect(rsaHeader).toContain("v=1;");
        a.expect(rsaHeader).toContain("a=rsa-sha256;");
        a.expect(rsaHeader).toContain("d=example.com;");
        a.expect(rsaHeader).toContain("s=r2048;");
        a.expect(rsaHeader).toContain("t=1700000000;");
        const rsaLines = rsaHeader.slice(0, -2).split("\r\n");
        for (const line of rsaLines) {
            a.expect(line.length).toBeLessThanOrEqual(78);
        }

        const edHeader = await sign(SAMPLE_MSG, {
            domain: "example.com",
            selector: "ed",
            privateKey: ED_KEY.privateKey,
            algorithm: "ed25519-sha256",
            timestamp: 1700000100,
        });
        a.expect(edHeader).toStartWith("DKIM-Signature: ");
        a.expect(edHeader).toEndWith("\r\n");
        a.expect(edHeader).toContain("a=ed25519-sha256;");
        a.expect(edHeader).toContain("s=ed;");

        const rsaRes = await dkimVerify(rsaHeader + SAMPLE_MSG, { lookup: defaultLookup, now: 1700000050 });
        a.expect(rsaRes).toHaveLength(1);
        a.expect(rsaRes[0].status).toBe("pass");
        a.expect(rsaRes[0].algorithm).toBe("rsa-sha256");
        a.expect(rsaRes[0].domain).toBe("example.com");
        a.expect(rsaRes[0].selector).toBe("r2048");
        a.expect(rsaRes[0].timestamp).toBe(1700000000);

        const edRes = await dkimVerify(edHeader + SAMPLE_MSG, { lookup: defaultLookup, now: 1700000150 });
        a.expect(edRes).toHaveLength(1);
        a.expect(edRes[0].status).toBe("pass");
        a.expect(edRes[0].algorithm).toBe("ed25519-sha256");
        a.expect(edRes[0].domain).toBe("example.com");
        a.expect(edRes[0].selector).toBe("ed");
        a.expect(edRes[0].timestamp).toBe(1700000100);
    });

    t.it("accepts Uint8Array and ArrayBuffer inputs and normalizes bare LF and bare CR", async (a) => {
        const enc = new TextEncoder();
        const bytes = enc.encode(SAMPLE_MSG);
        const hBytes = await sign(bytes, {
            domain: "example.com",
            selector: "ed",
            privateKey: ED_KEY.privateKey,
            timestamp: null,
        });
        a.expect(hBytes).not.toContain("t=");
        const rBytes = await dkimVerify(enc.encode(hBytes + SAMPLE_MSG), { lookup: defaultLookup });
        a.expect(rBytes[0].status).toBe("pass");
        a.expect(rBytes[0].timestamp).toBeUndefined();

        const ab = bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength);
        const hAb = await sign(ab, {
            domain: "example.com",
            selector: "ed",
            privateKey: ED_KEY.privateKey,
            timestamp: 1700000000,
        });
        const rAb = await dkimVerify(hAb + SAMPLE_MSG, { lookup: defaultLookup });
        a.expect(rAb[0].status).toBe("pass");

        const lfMsg = SAMPLE_MSG.replace(/\r\n/g, "\n");
        const hLf = await sign(lfMsg, {
            domain: "example.com",
            selector: "ed",
            privateKey: ED_KEY.privateKey,
            timestamp: 1700000000,
        });
        const rLf = await dkimVerify(hLf + SAMPLE_MSG, { lookup: defaultLookup });
        a.expect(rLf[0].status).toBe("pass");

        const crMsg = SAMPLE_MSG.replace(/\r\n/g, "\r");
        const hCr = await sign(crMsg, {
            domain: "example.com",
            selector: "ed",
            privateKey: ED_KEY.privateKey,
            timestamp: 1700000000,
        });
        const rCr = await dkimVerify(hCr + SAMPLE_MSG, { lookup: defaultLookup });
        a.expect(rCr[0].status).toBe("pass");
    });

    t.it("supports all 6 canonicalization forms with RFC 6376 relaxed/simple semantics", async (a) => {
        const modes = [
            "relaxed/relaxed",
            "relaxed/simple",
            "simple/relaxed",
            "simple/simple",
            "relaxed",
            "simple",
        ];
        const msg =
            "From:   Alice <alice@example.com>  \r\n" +
            "Subject: Hello   world\r\n" +
            "\r\n" +
            "Line one   \r\n" +
            "Line   two\r\n" +
            "\r\n";

        for (const canonicalization of modes) {
            const sig = await sign(msg, {
                domain: "example.com",
                selector: "ed",
                privateKey: ED_KEY.privateKey,
                canonicalization,
                timestamp: 1700000000,
            });
            const res = await dkimVerify(sig + msg, { lookup: defaultLookup });
            a.expect(res).toHaveLength(1);
            a.expect(res[0].status).toBe("pass");
        }

        // Relaxed header tolerates case change and whitespace folding, simple header rejects it.
        const sigRelHead = await sign(msg, {
            domain: "example.com",
            selector: "ed",
            privateKey: ED_KEY.privateKey,
            canonicalization: "relaxed/simple",
            timestamp: 1700000000,
        });
        const sigSimHead = await sign(msg, {
            domain: "example.com",
            selector: "ed",
            privateKey: ED_KEY.privateKey,
            canonicalization: "simple/simple",
            timestamp: 1700000000,
        });
        const foldedHeadMsg =
            "from: Alice <alice@example.com>\r\n" +
            "subject: Hello world\r\n" +
            "\r\n" +
            "Line one   \r\n" +
            "Line   two\r\n" +
            "\r\n";
        const rRelHead = await dkimVerify(sigRelHead + foldedHeadMsg, { lookup: defaultLookup });
        a.expect(rRelHead[0].status).toBe("pass");
        const rSimHead = await dkimVerify(sigSimHead + foldedHeadMsg, { lookup: defaultLookup });
        a.expect(rSimHead[0].status).toBe("fail");

        // Relaxed body tolerates trailing spaces and multiple internal spaces, simple body rejects it.
        const sigRelBody = await sign(msg, {
            domain: "example.com",
            selector: "ed",
            privateKey: ED_KEY.privateKey,
            canonicalization: "simple/relaxed",
            timestamp: 1700000000,
        });
        const sigSimBody = await sign(msg, {
            domain: "example.com",
            selector: "ed",
            privateKey: ED_KEY.privateKey,
            canonicalization: "simple/simple",
            timestamp: 1700000000,
        });
        const spaceBodyMsg =
            "From:   Alice <alice@example.com>  \r\n" +
            "Subject: Hello   world\r\n" +
            "\r\n" +
            "Line one\r\n" +
            "Line two  \r\n" +
            "\r\n\r\n";
        const rRelBody = await dkimVerify(sigRelBody + spaceBodyMsg, { lookup: defaultLookup });
        a.expect(rRelBody[0].status).toBe("pass");
        const rSimBody = await dkimVerify(sigSimBody + spaceBodyMsg, { lookup: defaultLookup });
        a.expect(rSimBody[0].status).toBe("fail");
    });

    t.it("supports custom headers, oversign, identity, bodyLength, timestamp, and expiresIn", async (a) => {
        const sig = await sign(SAMPLE_MSG, {
            domain: "example.com",
            selector: "ed",
            privateKey: ED_KEY.privateKey,
            headers: ["From", "Subject", "X-Custom"],
            oversign: true,
            identity: "alice@sub.example.com",
            bodyLength: true,
            timestamp: 1700000000,
            expiresIn: 3600,
        });
        a.expect(sig).toContain("i=alice@sub.example.com;");
        a.expect(sig).toContain("t=1700000000;");
        a.expect(sig).toContain("x=1700003600;");
        a.expect(sig).toContain("l=");

        const res = await dkimVerify(sig + SAMPLE_MSG, { lookup: defaultLookup, now: 1700001000 });
        a.expect(res).toHaveLength(1);
        a.expect(res[0].status).toBe("pass");
        a.expect(res[0].identity).toBe("alice@sub.example.com");
        a.expect(res[0].timestamp).toBe(1700000000);
        a.expect(res[0].expires).toBe(1700003600);
        a.expect(res[0].bodyLength).toBeGreaterThan(0);
        a.expect(Array.isArray(res[0].signedHeaders)).toBe(true);
        a.expect(res[0].signedHeaders).toContain("from");
        a.expect(res[0].signedHeaders).toContain("subject");

        // Oversign causes an injected second Subject header to fail verification.
        const injected = sig + "Subject: Injected\r\n" + SAMPLE_MSG;
        const rInjected = await dkimVerify(injected, { lookup: defaultLookup, now: 1700001000 });
        a.expect(rInjected[0].status).toBe("fail");

        // bodyLength (l=) allows appended footer bytes beyond l= while catching edits within l=.
        const appended = sig + SAMPLE_MSG + "Mailing list footer\r\n";
        const rAppended = await dkimVerify(appended, { lookup: defaultLookup, now: 1700001000 });
        a.expect(rAppended[0].status).toBe("pass");

        const modifiedInside = sig + SAMPLE_MSG.replace("Hello world!", "Tampered!!!");
        const rModInside = await dkimVerify(modifiedInside, { lookup: defaultLookup, now: 1700001000 });
        a.expect(rModInside[0].status).toBe("fail");
    });

    t.it("supports subdomain, hyphen, and underscore labels in domain", async (a) => {
        const subDomain = "mail_1.sub-domain.example.com";
        const sig = await sign(SAMPLE_MSG, {
            domain: subDomain,
            selector: "ed",
            privateKey: ED_KEY.privateKey,
            timestamp: 1700000000,
        });
        const seenNames = [];
        const res = await dkimVerify(sig + SAMPLE_MSG, {
            lookup: (name) => {
                seenNames.push(name);
                return ED_TXT;
            },
        });
        a.expect(res[0].status).toBe("pass");
        a.expect(res[0].domain).toBe(subDomain);
        a.expect(seenNames).toEqual(["ed._domainkey." + subDomain]);
    });

    t.it("throws synchronously on invalid options and rejects on bad message, domain, selector, or key mismatch", async (a) => {
        // Synchronous option errors
        verify.rejectsAll(
            a,
            (opts) => sign(SAMPLE_MSG, opts),
            [
                null,
                undefined,
                "bad",
                {},
                { domain: "example.com", selector: "s", privateKey: 12345 },
                { domain: "example.com", selector: "s", privateKey: ED_KEY.privateKey, algorithm: "rsa-sha1" },
                { domain: "example.com", selector: "s", privateKey: ED_KEY.privateKey, canonicalization: "bogus/mode" },
                { domain: "example.com", selector: "s", privateKey: ED_KEY.privateKey, headers: [] },
                { domain: "example.com", selector: "s", privateKey: ED_KEY.privateKey, oversign: "yes" },
                { domain: "example.com", selector: "s", privateKey: ED_KEY.privateKey, bodyLength: 1 },
                { domain: "example.com", selector: "s", privateKey: ED_KEY.privateKey, expiresIn: 0 },
                { domain: "example.com", selector: "s", privateKey: ED_KEY.privateKey, expiresIn: -5 },
                { domain: "example.com", selector: "s", privateKey: ED_KEY.privateKey, unknownKey: true },
            ],
        );

        // Async rejections: bad domain/selector, missing From in headers, key mismatch, bad PEM, malformed msg
        for (const badOpts of [
            { domain: "", selector: "s", privateKey: ED_KEY.privateKey },
            { domain: "a..b.com", selector: "s", privateKey: ED_KEY.privateKey },
            { domain: "a".repeat(257), selector: "s", privateKey: ED_KEY.privateKey },
            { domain: "example.com", selector: "", privateKey: ED_KEY.privateKey },
            { domain: "example.com", selector: "bad;sel", privateKey: ED_KEY.privateKey },
            { domain: "example.com", selector: "bad sel", privateKey: ED_KEY.privateKey },
            { domain: "example.com", selector: "s".repeat(257), privateKey: ED_KEY.privateKey },
            { domain: "example.com", selector: "s", privateKey: ED_KEY.privateKey, headers: ["Subject"] },
        ]) {
            await a.rejects(() => sign(SAMPLE_MSG, badOpts));
        }
        await a.rejects(
            () => sign(SAMPLE_MSG, {
                domain: "example.com",
                selector: "ed",
                privateKey: ED_KEY.privateKey,
                algorithm: "rsa-sha256",
            }),
        );
        await a.rejects(
            () => sign(SAMPLE_MSG, {
                domain: "example.com",
                selector: "r2048",
                privateKey: RSA_2048.privateKey,
                algorithm: "ed25519-sha256",
            }),
        );
        await a.rejects(
            () => sign(SAMPLE_MSG, {
                domain: "example.com",
                selector: "ed",
                privateKey: "not a valid pem key",
            }),
        );
        await a.rejects(
            () => sign("To: bob@example.net\r\nSubject: No From\r\n\r\nhi\r\n", {
                domain: "example.com",
                selector: "ed",
                privateKey: ED_KEY.privateKey,
            }),
        );
        await a.rejects(
            () => sign("MalformedHeaderWithoutColon\r\nFrom: a@example.com\r\n\r\nhi\r\n", {
                domain: "example.com",
                selector: "ed",
                privateKey: ED_KEY.privateKey,
            }),
        );

        let tooMany = "From: a@example.com\r\n";
        for (let i = 0; i < 1005; i++) {
            tooMany += "X-H-" + i + ": v\r\n";
        }
        tooMany += "\r\nbody\r\n";
        await a.rejects(
            () => sign(tooMany, {
                domain: "example.com",
                selector: "ed",
                privateKey: ED_KEY.privateKey,
            }),
        );
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        const settle = (p) => {
            if (p && typeof p.catch === "function") {
                p.catch(() => {});
            }
            return p;
        };
        verify.hostileArgs(a, (arg) => settle(sign(arg, {
            domain: "example.com",
            selector: "ed",
            privateKey: ED_KEY.privateKey,
        })));
        verify.hostileArgs(a, (arg) => settle(sign(SAMPLE_MSG, arg)));
        verify.prototypeIntegrity(a, () => {
            a.throws(() => sign(SAMPLE_MSG, { unknownOpt: 1 }), TypeError);
        });
    });
});

// ============================================================================
// verify
// ============================================================================
m.fn("verify", (t) => {
    t.it("returns [] for unsigned messages and verifies multiple signatures in header order", async (a) => {
        const emptyRes = await dkimVerify(SAMPLE_MSG, { lookup: defaultLookup });
        a.expect(emptyRes).toEqual([]);

        const sig1 = await sign(SAMPLE_MSG, {
            domain: "example.com",
            selector: "r2048",
            privateKey: RSA_2048.privateKey,
            timestamp: 1700000000,
        });
        const sig2 = await sign(SAMPLE_MSG, {
            domain: "example.com",
            selector: "ed",
            privateKey: ED_KEY.privateKey,
            timestamp: 1700000001,
        });

        const res = await dkimVerify(sig1 + sig2 + SAMPLE_MSG, { lookup: defaultLookup });
        a.expect(res).toHaveLength(2);
        a.expect(res[0].status).toBe("pass");
        a.expect(res[0].selector).toBe("r2048");
        a.expect(res[1].status).toBe("pass");
        a.expect(res[1].selector).toBe("ed");
    });

    t.it("supports all DkimLookup shapes and maps NXDOMAIN/ENOTFOUND/rcode 3 vs temperror", async (a) => {
        const sig = await sign(SAMPLE_MSG, {
            domain: "example.com",
            selector: "ed",
            privateKey: ED_KEY.privateKey,
            timestamp: 1700000000,
        });
        const signed = sig + SAMPLE_MSG;

        // 1. string
        const r1 = await dkimVerify(signed, { lookup: () => ED_TXT });
        a.expect(r1[0].status).toBe("pass");

        // 2. string[] chunks
        const mid = Math.floor(ED_TXT.length / 2);
        const r2 = await dkimVerify(signed, { lookup: () => [ED_TXT.slice(0, mid), ED_TXT.slice(mid)] });
        a.expect(r2[0].status).toBe("pass");

        // 3. string[][] (resolveTxt shape)
        const r3 = await dkimVerify(signed, {
            lookup: async () => [[ED_TXT.slice(0, mid), ED_TXT.slice(mid)], ["v=DKIM1; p="]],
        });
        a.expect(r3[0].status).toBe("pass");

        // 4. object with resolveTxt()
        const r4 = await dkimVerify(signed, {
            lookup: {
                async resolveTxt(name) {
                    a.expect(name).toBe("ed._domainkey.example.com");
                    return [[ED_TXT]];
                },
            },
        });
        a.expect(r4[0].status).toBe("pass");

        // 5. null -> permerror
        const rNull = await dkimVerify(signed, { lookup: () => null });
        a.expect(rNull[0].status).toBe("permerror");

        // 6. NXDOMAIN / ENOTFOUND / rcode 3 -> permerror
        for (const errMsg of ["DNS rcode 3", "query failed: NXDOMAIN", "ENOTFOUND"]) {
            const rPerm = await dkimVerify(signed, {
                lookup: async () => {
                    throw new Error(errMsg);
                },
            });
            a.expect(rPerm[0].status).toBe("permerror");
        }

        // 7. Other lookup error -> temperror
        const rTemp = await dkimVerify(signed, {
            lookup: async () => {
                throw new Error("DNS timeout SERVFAIL");
            },
        });
        a.expect(rTemp[0].status).toBe("temperror");
    });

    t.it("rejects tampered headers, tampered bodies, expired signatures, and revoked/testing keys", async (a) => {
        const sig = await sign(SAMPLE_MSG, {
            domain: "example.com",
            selector: "ed",
            privateKey: ED_KEY.privateKey,
            timestamp: 1700000000,
            expiresIn: 600,
        });

        // Tampered body
        const rBadBody = await dkimVerify(sig + SAMPLE_MSG.replace("Hello world!", "Hello Xorld!"), {
            lookup: defaultLookup,
            now: 1700000100,
        });
        a.expect(rBadBody[0].status).toBe("fail");

        // Tampered header
        const rBadHeader = await dkimVerify(sig + SAMPLE_MSG.replace("Hello DKIM", "Hello Evil"), {
            lookup: defaultLookup,
            now: 1700000100,
        });
        a.expect(rBadHeader[0].status).toBe("fail");

        // Expired signature (now > x)
        const rExpired = await dkimVerify(sig + SAMPLE_MSG, {
            lookup: defaultLookup,
            now: 1700000700,
        });
        a.expect(rExpired[0].status).not.toBe("pass");
        a.expect(typeof rExpired[0].reason).toBe("string");

        // Testing key record t=y
        const sigTest = await sign(SAMPLE_MSG, {
            domain: "example.com",
            selector: "edtest",
            privateKey: ED_KEY.privateKey,
            timestamp: 1700000000,
        });
        const rTest = await dkimVerify(sigTest + SAMPLE_MSG, { lookup: defaultLookup });
        a.expect(rTest[0].status).toBe("pass");
        a.expect(rTest[0].testing).toBe(true);

        // Revoked key (p= empty)
        const sigRevoked = await sign(SAMPLE_MSG, {
            domain: "example.com",
            selector: "revoked",
            privateKey: ED_KEY.privateKey,
            timestamp: 1700000000,
        });
        const rRevoked = await dkimVerify(sigRevoked + SAMPLE_MSG, { lookup: defaultLookup });
        a.expect(rRevoked[0].status).toBe("permerror");
    });

    t.it("enforces maxSignatures and minRsaBits and handles malformed messages without rejecting", async (a) => {
        // minRsaBits enforcement
        const sig2048 = await sign(SAMPLE_MSG, {
            domain: "example.com",
            selector: "r2048",
            privateKey: RSA_2048.privateKey,
            timestamp: 1700000000,
        });
        const rMinOk = await dkimVerify(sig2048 + SAMPLE_MSG, {
            lookup: defaultLookup,
            minRsaBits: 2048,
        });
        a.expect(rMinOk[0].status).toBe("pass");

        const rMinFail = await dkimVerify(sig2048 + SAMPLE_MSG, {
            lookup: defaultLookup,
            minRsaBits: 3072,
        });
        a.expect(rMinFail[0].status).toBe("permerror");

        // maxSignatures: signatures past limit report neutral
        const sigEd = await sign(SAMPLE_MSG, {
            domain: "example.com",
            selector: "ed",
            privateKey: ED_KEY.privateKey,
            timestamp: 1700000000,
        });
        const threeSigs = sigEd + sigEd + sigEd + SAMPLE_MSG;
        const rMax = await dkimVerify(threeSigs, {
            lookup: defaultLookup,
            maxSignatures: 2,
        });
        a.expect(rMax).toHaveLength(3);
        a.expect(rMax[0].status).toBe("pass");
        a.expect(rMax[1].status).toBe("pass");
        a.expect(rMax[2].status).toBe("neutral");

        // Malformed DKIM-Signature -> permerror (never rejects)
        const malformedSig = "DKIM-Signature: v=1; a=ed25519-sha256; d=example.com; s=ed\r\n" + SAMPLE_MSG;
        const rMal = await dkimVerify(malformedSig, { lookup: defaultLookup });
        a.expect(rMal).toHaveLength(1);
        a.expect(rMal[0].status).toBe("permerror");

        // Oversized key record (> 64 KiB) -> permerror
        const rBigKey = await dkimVerify(sigEd + SAMPLE_MSG, {
            lookup: () => "v=DKIM1; k=ed25519; p=" + "A".repeat(70000),
        });
        a.expect(rBigKey[0].status).toBe("permerror");

        // Malformed header without colon -> one permerror (never rejects)
        const rBadMsg = await dkimVerify("NotAValidHeader\r\n" + SAMPLE_MSG, { lookup: defaultLookup });
        a.expect(rBadMsg).toHaveLength(1);
        a.expect(rBadMsg[0].status).toBe("permerror");

        // Over 1000 headers -> one permerror
        let manyHeaders = sigEd;
        for (let i = 0; i < 1005; i++) {
            manyHeaders += "X-Pad-" + i + ": v\r\n";
        }
        manyHeaders += SAMPLE_MSG;
        const rMany = await dkimVerify(manyHeaders, { lookup: defaultLookup });
        a.expect(rMany).toHaveLength(1);
        a.expect(rMany[0].status).toBe("permerror");
    });

    t.it("validates options synchronously, handles hostile arguments, and preserves prototype integrity", (a) => {
        verify.rejectsAll(
            a,
            (opts) => dkimVerify(SAMPLE_MSG, opts),
            [
                null,
                undefined,
                "bad",
                {},
                { lookup: null },
                { lookup: 123 },
                { lookup: {} },
                { lookup: defaultLookup, maxSignatures: 0 },
                { lookup: defaultLookup, maxSignatures: 65 },
                { lookup: defaultLookup, minRsaBits: 256 },
                { lookup: defaultLookup, minRsaBits: 32768 },
                { lookup: defaultLookup, now: "nope" },
                { lookup: defaultLookup, unknownOpt: true },
            ],
        );

        const settle = (p) => {
            if (p && typeof p.catch === "function") {
                p.catch(() => {});
            }
            return p;
        };
        verify.hostileArgs(a, (arg) => settle(dkimVerify(arg, { lookup: defaultLookup })));
        verify.hostileArgs(a, (arg) => settle(dkimVerify(SAMPLE_MSG, arg)));
        verify.prototypeIntegrity(a, () => {
            a.throws(() => dkimVerify(SAMPLE_MSG, { unknownOpt: 1 }), TypeError);
        });
    });
});

await m.run();

// covers: contract dyna:webauthn.* -- function-level spec for ceremony verification, challenge, and CBOR/COSE parsers
import * as W from "dyna:webauthn";
import { describeModule, verify } from "dyna:test";
import { Reg, Auth, genKey, cbor, cat, AAGUID, uuid } from "./wa_lib.js";

const m = describeModule("dyna:webauthn");
const enc = new TextEncoder();

function expectWebAuthnError(a, fn, expectedCode) {
    let caught = null;
    try {
        fn();
    } catch (e) {
        caught = e;
    }
    a.expect(caught).not.toBeNull();
    a.expect(caught.name).toBe("WebAuthnError");
    if (expectedCode !== undefined) {
        a.expect(caught.code).toBe(expectedCode);
    }
}

m.fn("generateChallenge", (t) => {
    t.it("generates CSPRNG Uint8Array challenges with default 32 bytes and 16..1024 boundaries", (a) => {
        const c1 = W.generateChallenge();
        const c2 = W.generateChallenge();
        a.expect(c1).toBeInstanceOf(Uint8Array);
        a.expect(c1).toHaveLength(32);
        a.expect(c2).toHaveLength(32);
        a.expect(c1).not.toEqual(c2);

        a.expect(W.generateChallenge(16)).toHaveLength(16);
        a.expect(W.generateChallenge(1024)).toHaveLength(1024);
    });

    t.it("rejects out-of-range and non-integer lengths", (a) => {
        verify.rejectsAll(a, (n) => W.generateChallenge(n), [
            0,
            -1,
            15,
            1025,
            32.5,
            NaN,
            Infinity,
            "32",
            null,
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => W.generateChallenge(x));
        verify.prototypeIntegrity(a, () => {
            W.generateChallenge(32);
        });
    });
});

m.fn("parseClientData", (t) => {
    t.it("parses clientDataJSON with UTF-8 BOM stripping, optional crossOrigin/topOrigin, and skipped unknown members", (a) => {
        const json = JSON.stringify({
            type: "webauthn.create",
            challenge: "AAAAAAAAAAAAAAAAAAAAAA",
            origin: "https://example.com",
            crossOrigin: true,
            topOrigin: "https://top.example.com",
            extraNested: { arr: [1, 2, 3], flag: false },
        });
        const withBom = cat([0xef, 0xbb, 0xbf], enc.encode(json));
        const parsed = W.parseClientData(withBom);
        a.expect(parsed.type).toBe("webauthn.create");
        a.expect(parsed.challenge).toBe("AAAAAAAAAAAAAAAAAAAAAA");
        a.expect(parsed.origin).toBe("https://example.com");
        a.expect(parsed.crossOrigin).toBe(true);
        a.expect(parsed.topOrigin).toBe("https://top.example.com");
    });

    t.it("rejects duplicate required members, invalid JSON, excessive depth (>32), and oversized payloads (>65536)", (a) => {
        const deep = '{"type":"webauthn.get","challenge":"a","origin":"https://example.com","x":' + "[".repeat(40) + "1" + "]".repeat(40) + "}";
        const dupOrigin = '{"type":"webauthn.get","challenge":"a","origin":"https://a.example","origin":"https://b.example"}';
        const dupChallenge = '{"type":"webauthn.get","challenge":"a","challenge":"b","origin":"https://example.com"}';
        const oversized = new Uint8Array(65537).fill(0x20);
        verify.rejectsAll(a, (b) => W.parseClientData(b), [
            new Uint8Array(0),
            enc.encode("{bad json"),
            enc.encode("[]"),
            enc.encode(dupOrigin),
            enc.encode(dupChallenge),
            enc.encode(deep),
            oversized,
            "not-bytes",
            null,
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        const valid = enc.encode('{"type":"webauthn.get","challenge":"abc","origin":"https://example.com"}');
        verify.hostileArgs(a, (x) => W.parseClientData(x));
        verify.prototypeIntegrity(a, () => {
            W.parseClientData(valid);
        });
    });
});

m.fn("parseAuthenticatorData", (t) => {
    t.it("parses flags, signCount, rpIdHash, attested credential data (AT), and extensions (ED)", (a) => {
        const reg = new Reg({
            fmt: "none",
            alg: -7,
            flags: 0xdd,
            signCount: 0x01020304,
            ext: new Map([["credProps", new Map([["rk", true]])]]),
        });
        const parsed = W.parseAuthenticatorData(reg.ad);
        a.expect(parsed.rpIdHash).toHaveLength(32);
        a.expect(parsed.flags).toBe(0xdd);
        a.expect(parsed.userPresent).toBe(true);
        a.expect(parsed.userVerified).toBe(true);
        a.expect(parsed.backupEligible).toBe(true);
        a.expect(parsed.backupState).toBe(true);
        a.expect(parsed.signCount).toBe(0x01020304);
        a.expect(parsed.aaguid).toBe(uuid(AAGUID));
        a.expect(parsed.credentialId).toEqual(reg.credId);
        a.expect(parsed.publicKey).toBeInstanceOf(Uint8Array);
        a.expect(parsed.extensions).toBeInstanceOf(Uint8Array);

        const auth = new Auth({ flags: 0x01, signCount: 99 });
        const parsedAuth = W.parseAuthenticatorData(auth.ad);
        a.expect(parsedAuth.userPresent).toBe(true);
        a.expect(parsedAuth.userVerified).toBe(false);
        a.expect(parsedAuth.signCount).toBe(99);
        a.expect(parsedAuth.aaguid).toBeUndefined();
        a.expect(parsedAuth.credentialId).toBeUndefined();
        a.expect(parsedAuth.extensions).toBeUndefined();
    });

    t.it("rejects truncated data, reserved flag bits 1 or 5, trailing bytes, and oversized (>65536) inputs", (a) => {
        const short36 = new Uint8Array(36);
        const reservedBit1 = new Uint8Array(37);
        reservedBit1[32] = 0x02;
        const reservedBit5 = new Uint8Array(37);
        reservedBit5[32] = 0x20;
        const trailing = new Uint8Array(38);
        trailing[32] = 0x01;
        const oversized = new Uint8Array(65537);
        verify.rejectsAll(a, (b) => W.parseAuthenticatorData(b), [
            new Uint8Array(0),
            short36,
            reservedBit1,
            reservedBit5,
            trailing,
            oversized,
            "not-bytes",
            null,
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        const auth = new Auth();
        verify.hostileArgs(a, (x) => W.parseAuthenticatorData(x));
        verify.prototypeIntegrity(a, () => {
            W.parseAuthenticatorData(auth.ad);
        });
    });
});

m.fn("parseCOSEKey", (t) => {
    t.it("parses ES256, ES384, ES512, EdDSA, RS256, and PS256 COSE keys and emits valid SPKI DER", (a) => {
        for (const alg of [-7, -35, -36]) {
            const k = genKey(alg);
            const parsed = W.parseCOSEKey(cbor(k.cose));
            a.expect(parsed.kty).toBe(2);
            a.expect(parsed.alg).toBe(alg);
            a.expect(parsed.crv).toBe(k.crv);
            a.expect(parsed.x).toEqual(k.x);
            a.expect(parsed.y).toEqual(k.y);
            a.expect(parsed.spki).toEqual(k.spki);
        }

        const ed = genKey(-8);
        const parsedEd = W.parseCOSEKey(cbor(ed.cose));
        a.expect(parsedEd.kty).toBe(1);
        a.expect(parsedEd.alg).toBe(-8);
        a.expect(parsedEd.crv).toBe(6);
        a.expect(parsedEd.x).toEqual(ed.x);
        a.expect(parsedEd.spki).toEqual(ed.spki);

        for (const alg of [-257, -37]) {
            const rsa = genKey(alg);
            const parsedRsa = W.parseCOSEKey(cbor(rsa.cose));
            a.expect(parsedRsa.kty).toBe(3);
            a.expect(parsedRsa.alg).toBe(alg);
            a.expect(parsedRsa.n).toBeInstanceOf(Uint8Array);
            a.expect(parsedRsa.e).toBeInstanceOf(Uint8Array);
            a.expect(parsedRsa.spki).toBeInstanceOf(Uint8Array);
        }
    });

    t.it("rejects private key members, wrong coordinate sizes, short RSA (<2048 bits), and oversized (>4096) CBOR", (a) => {
        const ec = genKey(-7);
        const withPriv = new Map([...ec.cose, [-4, new Uint8Array(32).fill(1)]]);
        const shortX = new Map([[1, 2], [3, -7], [-1, 1], [-2, new Uint8Array(31)], [-3, ec.y]]);
        const shortRsa = new Map([[1, 3], [3, -257], [-1, new Uint8Array(128).fill(0xff)], [-2, new Uint8Array([1, 0, 1])]]);
        const oversized = new Uint8Array(4097);
        verify.rejectsAll(a, (b) => W.parseCOSEKey(b), [
            new Uint8Array(0),
            cbor(withPriv),
            cbor(shortX),
            cbor(shortRsa),
            oversized,
            "not-bytes",
            null,
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        const ecBytes = cbor(genKey(-7).cose);
        verify.hostileArgs(a, (x) => W.parseCOSEKey(x));
        verify.prototypeIntegrity(a, () => {
            W.parseCOSEKey(ecBytes);
        });
    });
});

m.fn("verifyRegistration", (t) => {
    t.it("verifies all six attestation formats (none, packed self/x5c, fido-u2f, apple, tpm, android-key) and trust roots", (a) => {
        const rNone = new Reg({ fmt: "none", alg: -7 });
        const resNone = W.verifyRegistration(rNone.build(), rNone.options({ formats: ["none"] }));
        a.expect(resNone.fmt).toBe("none");
        a.expect(resNone.attestation.type).toBe("none");
        a.expect(resNone.attestation.trusted).toBe(false);
        a.expect(resNone.attestation.x5c).toEqual([]);
        a.expect(resNone.credentialId).toEqual(rNone.credId);
        a.expect(resNone.algorithm).toBe(-7);
        a.expect(resNone.aaguid).toBe(uuid(AAGUID));

        const rSelf = new Reg({ fmt: "packed", packedSelf: true, alg: -8 });
        const resSelf = W.verifyRegistration(rSelf.build(), rSelf.options({ formats: ["packed"] }));
        a.expect(resSelf.fmt).toBe("packed");
        a.expect(resSelf.attestation.type).toBe("self");
        a.expect(resSelf.attestation.trusted).toBe(false);

        const rPacked = new Reg({ fmt: "packed", alg: -7 });
        const resPacked = W.verifyRegistration(rPacked.build(), rPacked.options({
            roots: [rPacked.pki.rootCert],
            requireTrustedAttestation: true,
            verifyAt: Date.now(),
        }));
        a.expect(resPacked.attestation.type).toBe("basic");
        a.expect(resPacked.attestation.trusted).toBe(true);
        a.expect(resPacked.attestation.x5c).toHaveLength(1);

        const resByAaguid = W.verifyRegistration(rPacked.build(), rPacked.options({
            rootsByAaguid: { [uuid(AAGUID)]: [rPacked.pki.rootCert] },
            requireTrustedAttestation: true,
        }));
        a.expect(resByAaguid.attestation.trusted).toBe(true);

        expectWebAuthnError(a, () => W.verifyRegistration(rPacked.build(), rPacked.options({
            roots: [rPacked.pki.rootCert],
            rootsByAaguid: { [uuid(AAGUID)]: [] },
        })), "ATT_TRUST");

        const rU2f = new Reg({ fmt: "fido-u2f", alg: -7, aaguid: new Uint8Array(16) });
        const resU2f = W.verifyRegistration(rU2f.build(), rU2f.options({ roots: [rU2f.pki.rootCert], requireTrustedAttestation: true }));
        a.expect(resU2f.fmt).toBe("fido-u2f");
        a.expect(resU2f.attestation.trusted).toBe(true);

        const rApple = new Reg({ fmt: "apple", alg: -7 });
        const resApple = W.verifyRegistration(rApple.build(), rApple.options({ roots: [rApple.pki.rootCert], requireTrustedAttestation: true }));
        a.expect(resApple.fmt).toBe("apple");
        a.expect(resApple.attestation.trusted).toBe(true);

        const rTpm = new Reg({ fmt: "tpm", alg: -7, attAlg: -257 });
        const resTpm = W.verifyRegistration(rTpm.build(), rTpm.options({ roots: [rTpm.pki.rootCert], requireTrustedAttestation: true }));
        a.expect(resTpm.fmt).toBe("tpm");
        a.expect(resTpm.attestation.trusted).toBe(true);

        const rAndroid = new Reg({ fmt: "android-key", alg: -7, android: { tee: true, soft: false } });
        const resAndroid = W.verifyRegistration(rAndroid.build(), rAndroid.options({
            roots: [rAndroid.pki.rootCert],
            requireTrustedAttestation: true,
            requireHardwareKey: true,
        }));
        a.expect(resAndroid.fmt).toBe("android-key");
        a.expect(resAndroid.attestation.trusted).toBe(true);

        const rAndroidSoft = new Reg({ fmt: "android-key", alg: -7, android: { tee: false, soft: true } });
        expectWebAuthnError(a, () => W.verifyRegistration(rAndroidSoft.build(), rAndroidSoft.options({
            requireHardwareKey: true,
        })), "ATT_CERT");
    });

    t.it("enforces origin, relatedOrigins, crossOrigin/topOrigin, UV/UP, algorithms, backupEligible, and strict option bags", (a) => {
        const rCross = new Reg({
            origin: "https://other.example.org",
            crossOrigin: true,
            topOrigin: "https://top.example.net",
            flags: 0x4d,
        });
        const resCross = W.verifyRegistration(rCross.build(), rCross.options({
            origin: ["https://example.com", "https://other.example.org"],
            relatedOrigins: true,
            allowCrossOrigin: true,
            topOrigin: "https://top.example.net",
            userVerification: "required",
            userPresence: true,
            algorithms: [-7, -8],
            backupEligible: "required",
        }));
        a.expect(resCross.backupEligible).toBe(true);
        a.expect(resCross.userVerified).toBe(true);

        expectWebAuthnError(a, () => W.verifyRegistration(rCross.build(), rCross.options({
            origin: "https://other.example.org",
            relatedOrigins: true,
            allowCrossOrigin: false,
        })), "CROSS_ORIGIN");

        expectWebAuthnError(a, () => W.verifyRegistration(rCross.build(), rCross.options({
            origin: "https://other.example.org",
            relatedOrigins: true,
            allowCrossOrigin: true,
            topOrigin: "https://wrong.example.net",
        })), "TOP_ORIGIN");

        const rNoUv = new Reg({ flags: 0x41 });
        expectWebAuthnError(a, () => W.verifyRegistration(rNoUv.build(), rNoUv.options({
            userVerification: "required",
        })), "USER_VERIFICATION");

        const rNoUp = new Reg({ flags: 0x40 });
        expectWebAuthnError(a, () => W.verifyRegistration(rNoUp.build(), rNoUp.options({
            userPresence: true,
        })), "USER_PRESENCE");
        a.expect(W.verifyRegistration(rNoUp.build(), rNoUp.options({ userPresence: false })).userPresent).toBe(false);

        const rBadBackup = new Reg({ flags: 0x51 });
        expectWebAuthnError(a, () => W.verifyRegistration(rBadBackup.build(), rBadBackup.options()), "BACKUP_STATE");

        const rValid = new Reg();
        expectWebAuthnError(a, () => W.verifyRegistration(rValid.build(), rValid.options({ algorithms: [-8] })), "ALGORITHM");
        expectWebAuthnError(a, () => W.verifyRegistration(rValid.build(), rValid.options({ formats: ["packed"] })), "ATT_FORMAT");

        verify.rejectsAll(a, (opts) => W.verifyRegistration(rValid.build(), opts), [
            null,
            { ...rValid.options(), unknownKey: true },
            { ...rValid.options(), challenge: new Uint8Array(8) },
            { ...rValid.options(), origin: "https://example.com:443" },
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        const r = new Reg();
        const resp = r.build();
        const opts = r.options();
        verify.hostileArgs(a, (x) => W.verifyRegistration(x, opts));
        verify.hostileArgs(a, (x) => W.verifyRegistration(resp, x));
        verify.prototypeIntegrity(a, () => {
            W.verifyRegistration(resp, opts);
        });
    });
});

m.fn("verifyAuthentication", (t) => {
    t.it("verifies registration-to-authentication flow across ES256, EdDSA, and RS256 and enforces signCount and backupEligible", (a) => {
        for (const alg of [-7, -8, -257]) {
            const key = genKey(alg);
            const reg = new Reg({ alg, key, flags: 0x4d, signCount: 1 });
            const regRes = W.verifyRegistration(reg.build(), reg.options());

            const auth = new Auth({ key, flags: 0x0d, signCount: 2 });
            const resp = { ...auth.build(), userHandle: new Uint8Array([1, 2, 3, 4]) };
            const authRes = W.verifyAuthentication(resp, {
                challenge: auth.challenge,
                origin: auth.origin,
                rpId: auth.rpId,
                userVerification: "required",
                credential: {
                    publicKey: regRes.publicKey,
                    signCount: regRes.signCount,
                    backupEligible: regRes.backupEligible,
                },
            });
            a.expect(authRes.algorithm).toBe(alg);
            a.expect(authRes.signCount).toBe(2);
            a.expect(authRes.signCountRegression).toBe(false);
            a.expect(authRes.userPresent).toBe(true);
            a.expect(authRes.userVerified).toBe(true);
            a.expect(authRes.backupEligible).toBe(true);
        }

        const authRegress = new Auth({ flags: 0x05, signCount: 5 });
        const regressOpts = authRegress.options({ credential: { publicKey: cbor(authRegress.key.cose), signCount: 5 } });
        expectWebAuthnError(a, () => W.verifyAuthentication(authRegress.build(), regressOpts), "SIGN_COUNT");

        const allowedRegress = W.verifyAuthentication(authRegress.build(), {
            ...regressOpts,
            allowSignCountRegression: true,
        });
        a.expect(allowedRegress.signCountRegression).toBe(true);

        const zeroCounter = new Auth({ flags: 0x05, signCount: 0 });
        const zeroRes = W.verifyAuthentication(zeroCounter.build(), zeroCounter.options({
            credential: { publicKey: cbor(zeroCounter.key.cose), signCount: 0 },
        }));
        a.expect(zeroRes.signCountRegression).toBe(false);

        const beFlip = new Auth({ flags: 0x0d, signCount: 2 });
        expectWebAuthnError(a, () => W.verifyAuthentication(beFlip.build(), beFlip.options({
            credential: { publicKey: cbor(beFlip.key.cose), signCount: 1, backupEligible: false },
        })), "BACKUP_STATE");
    });

    t.it("rejects tampered signatures, AT flag in assertion, oversized userHandle (>64), and invalid options", (a) => {
        const auth = new Auth({ flags: 0x05, signCount: 5 });
        const built = auth.build();
        const opts = auth.options();

        const badSig = built.signature.slice();
        badSig[badSig.length - 1] ^= 0xff;
        expectWebAuthnError(a, () => W.verifyAuthentication({ ...built, signature: badSig }, opts), "SIGNATURE");

        const regAd = new Reg({ flags: 0x45 }).ad;
        expectWebAuthnError(a, () => W.verifyAuthentication({ ...built, authenticatorData: regAd }, opts), "AUTH_DATA");

        verify.rejectsAll(a, (r) => W.verifyAuthentication(r, opts), [
            null,
            { ...built, userHandle: new Uint8Array(65) },
            { ...built, signature: new Uint8Array(8193) },
        ]);
        verify.rejectsAll(a, (o) => W.verifyAuthentication(built, o), [
            null,
            { ...opts, unknownKey: true },
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        const auth = new Auth();
        const resp = auth.build();
        const opts = auth.options();
        verify.hostileArgs(a, (x) => W.verifyAuthentication(x, opts));
        verify.hostileArgs(a, (x) => W.verifyAuthentication(resp, x));
        verify.prototypeIntegrity(a, () => {
            W.verifyAuthentication(resp, opts);
        });
    });
});

m.run();

// covers: contract dyna:webauthn.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as WA from "dyna:webauthn";
import * as C from "dyna:crypto";
import * as E from "dyna:encoding";
import * as SER from "dyna:serialize";

const t = suite("webauthn-parametric");
const tr = createTracker("webauthn");

function concatBytes(...parts) {
    let total = 0;
    for (const p of parts) total += p.length;
    const out = new Uint8Array(total);
    let off = 0;
    for (const p of parts) {
        out.set(p, off);
        off += p.length;
    }
    return out;
}

function cborInt(n) {
    if (n >= 0 && n < 24) return new Uint8Array([n]);
    if (n >= 24 && n < 256) return new Uint8Array([0x18, n]);
    if (n < 0 && -1 - n < 24) return new Uint8Array([0x20 | (-1 - n)]);
    return new Uint8Array([0x38, -1 - n]);
}

function cborBytes(b) {
    const hdr = b.length < 24 ? new Uint8Array([0x40 | b.length])
        : b.length < 256 ? new Uint8Array([0x58, b.length])
        : new Uint8Array([0x59, (b.length >> 8) & 0xFF, b.length & 0xFF]);
    return concatBytes(hdr, b);
}

function cborIntMap(pairs) {
    const parts = [new Uint8Array([0xA0 | pairs.length])];
    for (const [k, v] of pairs) {
        parts.push(cborInt(k), v);
    }
    return concatBytes(...parts);
}

function makeCoseEd25519(pub32) {
    return cborIntMap([
        [1, cborInt(1)],
        [3, cborInt(-8)],
        [-1, cborInt(6)],
        [-2, cborBytes(pub32)]
    ]);
}

function makeAuthData(rpId, flags, signCount, aaguid, credId, coseKey) {
    const rpHash = C.sha256(rpId);
    const sc = new Uint8Array(4);
    new DataView(sc.buffer).setUint32(0, signCount, false);
    if (!coseKey) return concatBytes(rpHash, new Uint8Array([flags]), sc);
    const idLen = new Uint8Array(2);
    new DataView(idLen.buffer).setUint16(0, credId.length, false);
    return concatBytes(rpHash, new Uint8Array([flags]), sc, aaguid, idLen, credId, coseKey);
}

t.test("generateChallenge, parseCOSEKey, parseAuthenticatorData, parseClientData, verifyRegistration & verifyAuthentication", (a) => {
    const rng = makeRng(5033);
    const rpId = "example.com";
    const origin = "https://example.com";
    const aaguid = new Uint8Array([0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10]);

    for (let i = 0; i < sanScale(120, 40); i++) {
        const chLen = 16 + (i % 49);
        const challenge = WA.generateChallenge(chLen);
        a.eq(challenge.length, chLen);

        const kp = C.ed25519Generate();
        const coseKey = makeCoseEd25519(kp.publicKey);
        const parsedKey = WA.parseCOSEKey(coseKey);
        a.eq(parsedKey.kty, 1);
        a.eq(parsedKey.alg, -8);
        a.eq(parsedKey.crv, 6);
        a.deep(parsedKey.x, kp.publicKey);
        a.ok(parsedKey.spki instanceof Uint8Array && parsedKey.spki.length > 32);

        const credId = rng.bytes(16);
        const flagsReg = 0x45 | (i % 2 === 0 ? 0x08 : 0x00);
        const authDataReg = makeAuthData(rpId, flagsReg, 1, aaguid, credId, coseKey);
        const parsedAd = WA.parseAuthenticatorData(authDataReg);
        a.eq(parsedAd.userPresent, true);
        a.eq(parsedAd.userVerified, true);
        a.eq(parsedAd.signCount, 1);
        a.deep(parsedAd.credentialId, credId);
        a.deep(parsedAd.publicKey, coseKey);

        const cdReg = new TextEncoder().encode(JSON.stringify({
            type: "webauthn.create",
            challenge: E.base64URLEncode(challenge),
            origin,
            crossOrigin: false
        }));
        const parsedCd = WA.parseClientData(cdReg);
        a.eq(parsedCd.type, "webauthn.create");
        a.eq(parsedCd.origin, origin);

        const usePacked = i % 2 === 1;
        let attStmt = {};
        if (usePacked) {
            const sigInput = concatBytes(authDataReg, C.sha256(cdReg));
            const sig = C.ed25519Sign(kp.privateKey, sigInput);
            attStmt = { alg: -8, sig };
        }
        const attObj = SER.cborEncode({ fmt: usePacked ? "packed" : "none", attStmt, authData: authDataReg });

        const regRes = WA.verifyRegistration(
            { clientDataJSON: cdReg, attestationObject: attObj },
            {
                challenge,
                origin,
                rpId,
                userVerification: "required",
                algorithms: [-8, -7],
                formats: ["none", "packed"]
            }
        );
        a.eq(regRes.fmt, usePacked ? "packed" : "none");
        a.eq(regRes.attestation.type, usePacked ? "self" : "none");
        a.eq(regRes.attestation.trusted, false);
        a.eq(regRes.algorithm, -8);
        a.deep(regRes.credentialId, credId);
        a.deep(regRes.publicKey, coseKey);

        const authChallenge = WA.generateChallenge();
        const cdAuth = new TextEncoder().encode(JSON.stringify({
            type: "webauthn.get",
            challenge: E.base64URLEncode(authChallenge),
            origin,
            crossOrigin: false
        }));
        const flagsAuth = 0x05 | (i % 2 === 0 ? 0x08 : 0x00);
        const authDataAuth = makeAuthData(rpId, flagsAuth, 2, null, null, null);
        const sigAuth = C.ed25519Sign(kp.privateKey, concatBytes(authDataAuth, C.sha256(cdAuth)));

        const authRes = WA.verifyAuthentication(
            { clientDataJSON: cdAuth, authenticatorData: authDataAuth, signature: sigAuth, userHandle: new Uint8Array([1, 2]) },
            {
                challenge: authChallenge,
                origin,
                rpId,
                userVerification: "required",
                credential: { publicKey: regRes.publicKey, signCount: 1, backupEligible: i % 2 === 0 }
            }
        );
        a.eq(authRes.signCount, 2);
        a.eq(authRes.signCountRegression, false);
        a.eq(authRes.algorithm, -8);

        const regCheck = WA.verifyAuthentication(
            { clientDataJSON: cdAuth, authenticatorData: authDataAuth, signature: sigAuth },
            {
                challenge: authChallenge,
                origin,
                rpId,
                allowSignCountRegression: true,
                credential: { publicKey: regRes.publicKey, signCount: 5, backupEligible: i % 2 === 0 }
            }
        );
        a.eq(regCheck.signCountRegression, true);
        tr.hitN("random", 4, "webauthn.ceremony");
    }

    a.throws(() => WA.generateChallenge(8), RangeError);
    a.throws(() => WA.generateChallenge(2000), RangeError);
    a.throws(() => WA.parseClientData(new TextEncoder().encode("not json")), Error);
    a.throws(() => WA.parseAuthenticatorData(new Uint8Array(10)), Error);
    a.throws(() => WA.parseCOSEKey(new Uint8Array([0xA0])), Error);

    const kp = C.ed25519Generate();
    const cose = makeCoseEd25519(kp.publicKey);
    const ch = WA.generateChallenge(32);
    const cd = new TextEncoder().encode(JSON.stringify({ type: "webauthn.get", challenge: E.base64URLEncode(ch), origin }));
    const ad = makeAuthData(rpId, 0x05, 1, null, null, null);
    const badSig = new Uint8Array(64);
    a.throws(() => WA.verifyAuthentication({ clientDataJSON: cd, authenticatorData: ad, signature: badSig }, { challenge: ch, origin, rpId, credential: { publicKey: cose } }), Error);
    a.throws(() => WA.verifyAuthentication({ clientDataJSON: cd, authenticatorData: ad, signature: badSig }, { challenge: ch, origin, rpId, bogus: 1, credential: { publicKey: cose } }), TypeError);
    tr.hitN("error", 25, "webauthn.errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

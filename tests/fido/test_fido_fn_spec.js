// covers: contract dyna:fido.* -- function-level spec for listDevices and Authenticator CTAP 2.3 methods and lifecycle
import { Authenticator, listDevices } from "dyna:fido";
import * as W from "dyna:webauthn";
import * as C from "dyna:crypto";
import { describeModule, verify } from "dyna:test";
import { clientDataBytes, ORIGIN, RP } from "../webauthn/wa_lib.js";
import { SoftFido } from "./soft_fido.js";

const m = describeModule("dyna:fido");
const enc = new TextEncoder();
const TEST_USER = { id: Uint8Array.of(1, 2, 3, 4), name: "alice@example.com", displayName: "Alice" };

function makeCeremony(type) {
    const challenge = W.generateChallenge();
    const clientDataJSON = clientDataBytes({ type, challenge });
    return { challenge, clientDataJSON, clientDataHash: C.sha256(clientDataJSON) };
}

async function expectFidoCode(a, promiseOrFn, expectedCode) {
    let caught = null;
    try {
        await (typeof promiseOrFn === "function" ? promiseOrFn() : promiseOrFn);
    } catch (e) {
        caught = e;
    }
    a.expect(caught).not.toBeNull();
    a.expect(caught.name).toBe("FidoError");
    a.expect(caught.code).toBe(expectedCode);
}

m.fn("listDevices", (t) => {
    t.it("resolves to an array of HidDevice records with valid field types", async (a) => {
        const devices = await listDevices();
        a.expect(Array.isArray(devices)).toBe(true);
        for (const d of devices) {
            a.expect(d.path).toBeTypeOf("string");
            a.expect(d.vendorId).toBeTypeOf("number");
            a.expect(d.productId).toBeTypeOf("number");
            a.expect(d.product).toBeTypeOf("string");
            a.expect(d.manufacturer).toBeTypeOf("string");
        }
    });

    t.it("preserves prototype integrity", async (a) => {
        let p;
        verify.prototypeIntegrity(a, () => {
            p = listDevices();
        });
        await p;
    });
});

m.cls("Authenticator", (c) => {
    c.fn("constructor", (t) => {
        t.it("accepts a custom Transport object and rejects malformed path or transport arguments", (a) => {
            const s = new SoftFido();
            const auth = new Authenticator(s.transport);
            try {
                a.expect(auth.closed).toBe(false);
            } finally {
                auth.close();
            }

            verify.rejectsAll(a, (arg) => new Authenticator(arg), [
                null,
                undefined,
                123,
                "",
                {},
                { read() {} },
                { write() {} },
                { read: "bad", write() {} },
            ]);
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new Authenticator(x));
            verify.prototypeIntegrity(a, () => {
                const s = new SoftFido();
                const auth = new Authenticator(s.transport);
                auth.close();
            });
        });
    });

    c.fn("getInfo", (t) => {
        t.it("decodes all CTAP 2.3 Info fields and enforces single-call BUSY concurrency", async (a) => {
            const s = new SoftFido({ maxList: 8, maxId: 128 });
            const auth = new Authenticator(s.transport);
            try {
                const info = await auth.getInfo({ timeoutMs: 5000 });
                a.expect(info.aaguid).toBe("abababab-abab-abab-abab-abababababab");
                a.expect(info.versions).toEqual(["FIDO_2_0", "FIDO_2_1"]);
                a.expect(info.extensions).toEqual(["hmac-secret"]);
                a.expect(info.options).toEqual({ rk: true, up: true, clientPin: false, pinUvAuthToken: true });
                a.expect(info.maxMsgSize).toBe(2048);
                a.expect(info.pinUvAuthProtocols).toEqual([2, 1]);
                a.expect(info.maxCredentialCountInList).toBe(8);
                a.expect(info.maxCredentialIdLength).toBe(128);
                a.expect(info.transports).toEqual(["usb"]);
                a.expect(info.algorithms).toEqual([{ type: "public-key", alg: -8 }, { type: "public-key", alg: -7 }]);
                a.expect(info.minPINLength).toBe(4);
                a.expect(info.firmwareVersion).toBe(7);
                a.expect(info.remainingDiscoverableCredentials).toBe(25);
                a.expect(s.violations).toEqual([]);
            } finally {
                auth.close();
            }

            const sBusy = new SoftFido({ hold: (code) => code === 4 });
            const busyAuth = new Authenticator(sBusy.transport);
            let timer = null;
            try {
                const p1 = busyAuth.getInfo({ timeoutMs: 5000 });
                while (!sBusy.pending) {
                    await new Promise((r) => {
                        timer = setTimeout(r, 2);
                    });
                    timer = null;
                }
                await expectFidoCode(a, () => busyAuth.getInfo(), "BUSY");
                sBusy.touch();
                const info2 = await p1;
                a.expect(info2.maxMsgSize).toBe(2048);
            } finally {
                if (timer !== null) clearTimeout(timer);
                busyAuth.close();
            }
        });

        t.it("rejects invalid options and preserves prototype integrity", async (a) => {
            const s = new SoftFido();
            const auth = new Authenticator(s.transport);
            try {
                for (const bad of [null, { timeoutMs: 0 }, { timeoutMs: 600001 }, { unknownKey: true }]) {
                    let threw = false;
                    try {
                        await auth.getInfo(bad);
                    } catch {
                        threw = true;
                    }
                    a.expect(threw).toBe(true);
                }
                verify.hostileArgs(a, (x) => {
                    const p = auth.getInfo(x);
                    if (p && typeof p.catch === "function") p.catch(() => {});
                    return p;
                });
                let p;
                verify.prototypeIntegrity(a, () => {
                    p = auth.getInfo();
                });
                await p;
            } finally {
                auth.close();
            }
        });
    });

    c.fn("makeCredential", (t) => {
        t.it("creates credentials verified by dyna:webauthn with extensions, excludeList, PIN, UV, and PQ algorithms", async (a) => {
            const s = new SoftFido({ pin: "1234", minPin: 4 });
            const auth = new Authenticator(s.transport);
            try {
                const c = makeCeremony("webauthn.create");
                const pinBytes = enc.encode("1234");
                const cred = await auth.makeCredential({
                    clientDataHash: c.clientDataHash,
                    rp: { id: RP, name: "Example" },
                    user: TEST_USER,
                    algorithms: [-8, -7],
                    residentKey: true,
                    pin: pinBytes,
                    extensions: { credProtect: 2, hmacSecret: true, minPinLength: true },
                    timeoutMs: 5000,
                });
                a.expect(cred.fmt).toBeTypeOf("string");
                a.expect(cred.authData).toBeInstanceOf(Uint8Array);
                a.expect(cred.attStmt).toBeInstanceOf(Uint8Array);
                a.expect(cred.attestationObject).toBeInstanceOf(Uint8Array);
                a.expect(cred.credentialId).toBeInstanceOf(Uint8Array);
                a.expect(cred.publicKey).toBeInstanceOf(Uint8Array);
                a.expect(cred.algorithm).toBe(-8);
                a.expect(cred.aaguid).toBe("abababab-abab-abab-abab-abababababab");
                a.expect(cred.userPresent).toBe(true);
                a.expect(cred.userVerified).toBe(true);
                a.expect(cred.extensions).toEqual({ credProtect: 2, hmacSecret: true, minPinLength: 4 });

                const rpRes = W.verifyRegistration(
                    { attestationObject: cred.attestationObject, clientDataJSON: c.clientDataJSON },
                    { challenge: c.challenge, origin: ORIGIN, rpId: RP, userVerification: "required" }
                );
                a.expect(rpRes.credentialId).toEqual(cred.credentialId);
                a.expect(rpRes.publicKey).toEqual(cred.publicKey);

                await expectFidoCode(a, () => auth.makeCredential({
                    clientDataHash: c.clientDataHash,
                    rp: { id: RP },
                    user: TEST_USER,
                    excludeList: [cred.credentialId],
                    pin: "1234",
                }), "CREDENTIAL_EXCLUDED");

                await expectFidoCode(a, () => auth.makeCredential({
                    clientDataHash: c.clientDataHash,
                    rp: { id: RP },
                    user: TEST_USER,
                    algorithms: [-257],
                    pin: "1234",
                }), "UNSUPPORTED_ALGORITHM");

                a.expect(s.violations).toEqual([]);
            } finally {
                auth.close();
            }

            const sPq = new SoftFido({ algs: [-49], fmt: "none" });
            const authPq = new Authenticator(sPq.transport);
            try {
                const pqCred = await authPq.makeCredential({
                    clientDataHash: new Uint8Array(32).fill(7),
                    rp: { id: RP },
                    user: TEST_USER,
                });
                a.expect(pqCred.algorithm).toBe(-49);
                a.expect(pqCred.publicKey.length).toBeGreaterThan(1952);
                a.expect(sPq.violations).toEqual([]);
            } finally {
                authPq.close();
            }
        });

        t.it("rejects invalid option bags and handles hostile arguments", async (a) => {
            const s = new SoftFido();
            const auth = new Authenticator(s.transport);
            try {
                const base = { clientDataHash: new Uint8Array(32), rp: { id: RP }, user: TEST_USER };
                for (const bad of [
                    null,
                    { ...base, clientDataHash: new Uint8Array(16) },
                    { ...base, rp: { id: "" } },
                    { ...base, unknownKey: true },
                    { ...base, extensions: { credProtect: 4 } },
                ]) {
                    let threw = false;
                    try {
                        await auth.makeCredential(bad);
                    } catch {
                        threw = true;
                    }
                    a.expect(threw).toBe(true);
                }
                verify.hostileArgs(a, (x) => {
                    const p = auth.makeCredential(x);
                    if (p && typeof p.catch === "function") p.catch(() => {});
                    return p;
                });
            } finally {
                auth.close();
            }
        });
    });

    c.fn("getAssertion", (t) => {
        t.it("produces verifiable assertions for allowList, discoverable credentials, silent UP=false, and hmacSecret", async (a) => {
            const s = new SoftFido({ pin: "1234" });
            const auth = new Authenticator(s.transport);
            try {
                const cReg = makeCeremony("webauthn.create");
                const cred1 = await auth.makeCredential({
                    clientDataHash: cReg.clientDataHash,
                    rp: { id: RP, name: "Example" },
                    user: { id: Uint8Array.of(1), name: "u1", displayName: "User 1" },
                    residentKey: true,
                    pin: "1234",
                    extensions: { hmacSecret: true },
                });
                const cred2 = await auth.makeCredential({
                    clientDataHash: new Uint8Array(32).fill(2),
                    rp: { id: RP, name: "Example" },
                    user: { id: Uint8Array.of(2), name: "u2", displayName: "User 2" },
                    residentKey: true,
                    pin: "1234",
                });

                const cGet = makeCeremony("webauthn.get");
                const salt1 = new Uint8Array(32).fill(0x11);
                const salt2 = new Uint8Array(32).fill(0x22);
                const [as1] = await auth.getAssertion({
                    rpId: RP,
                    clientDataHash: cGet.clientDataHash,
                    allowList: [cred1.credentialId],
                    pin: "1234",
                    extensions: { hmacSecret: { salt1, salt2 } },
                });
                a.expect(as1.credentialId).toEqual(cred1.credentialId);
                a.expect(as1.userPresent).toBe(true);
                a.expect(as1.userVerified).toBe(true);
                a.expect(as1.extensions.hmacSecret).toHaveLength(64);

                const rpAuth = W.verifyAuthentication(
                    { clientDataJSON: cGet.clientDataJSON, authenticatorData: as1.authData, signature: as1.signature },
                    { challenge: cGet.challenge, origin: ORIGIN, rpId: RP, userVerification: "required", credential: { publicKey: cred1.publicKey, signCount: 0 } }
                );
                a.expect(rpAuth.userVerified).toBe(true);

                const all = await auth.getAssertion({
                    rpId: RP,
                    clientDataHash: new Uint8Array(32).fill(3),
                    pin: "1234",
                });
                a.expect(all).toHaveLength(2);
                a.expect(all[0].credentialId).toEqual(cred1.credentialId);
                a.expect(all[1].credentialId).toEqual(cred2.credentialId);

                const [silent] = await auth.getAssertion({
                    rpId: RP,
                    clientDataHash: new Uint8Array(32).fill(4),
                    allowList: [cred1.credentialId],
                    userPresence: false,
                });
                a.expect(silent.userPresent).toBe(false);

                await expectFidoCode(a, () => auth.getAssertion({
                    rpId: "other.example",
                    clientDataHash: new Uint8Array(32),
                }), "NO_CREDENTIALS");
                a.expect(s.violations).toEqual([]);
            } finally {
                auth.close();
            }
        });

        t.it("rejects invalid option bags and handles hostile arguments", async (a) => {
            const s = new SoftFido();
            const auth = new Authenticator(s.transport);
            try {
                const base = { rpId: RP, clientDataHash: new Uint8Array(32) };
                for (const bad of [
                    null,
                    { ...base, rpId: "" },
                    { ...base, clientDataHash: new Uint8Array(10) },
                    { ...base, unknownKey: true },
                    { ...base, extensions: { hmacSecret: { salt1: new Uint8Array(16) } } },
                ]) {
                    let threw = false;
                    try {
                        await auth.getAssertion(bad);
                    } catch {
                        threw = true;
                    }
                    a.expect(threw).toBe(true);
                }
                verify.hostileArgs(a, (x) => {
                    const p = auth.getAssertion(x);
                    if (p && typeof p.catch === "function") p.catch(() => {});
                    return p;
                });
            } finally {
                auth.close();
            }
        });
    });

    c.fn("getPinRetries", (t) => {
        t.it("reports PIN retries and powerCycleRequired across failed and successful PIN attempts", async (a) => {
            const s = new SoftFido({ pin: "1234", powerCycle: true });
            const auth = new Authenticator(s.transport);
            try {
                a.expect(await auth.getPinRetries()).toEqual({ retries: 8, powerCycleRequired: true });
                await expectFidoCode(a, () => auth.makeCredential({
                    clientDataHash: new Uint8Array(32),
                    rp: { id: RP },
                    user: TEST_USER,
                    pin: "wrong",
                }), "PIN_INVALID");
                a.expect(await auth.getPinRetries()).toEqual({ retries: 7, powerCycleRequired: true });
                a.expect(s.violations).toEqual([]);
            } finally {
                auth.close();
            }
        });

        t.it("preserves prototype integrity", async (a) => {
            const s = new SoftFido({ pin: "1234" });
            const auth = new Authenticator(s.transport);
            try {
                let p;
                verify.prototypeIntegrity(a, () => {
                    p = auth.getPinRetries();
                });
                await p;
            } finally {
                auth.close();
            }
        });
    });

    c.fn("getUvRetries", (t) => {
        t.it("returns built-in UV retry count", async (a) => {
            const s = new SoftFido({ options: { uv: true }, uvRetries: 3 });
            const auth = new Authenticator(s.transport);
            try {
                a.expect(await auth.getUvRetries()).toEqual({ retries: 3 });
                a.expect(s.violations).toEqual([]);
            } finally {
                auth.close();
            }
        });

        t.it("preserves prototype integrity", async (a) => {
            const s = new SoftFido({ options: { uv: true }, uvRetries: 3 });
            const auth = new Authenticator(s.transport);
            try {
                let p;
                verify.prototypeIntegrity(a, () => {
                    p = auth.getUvRetries();
                });
                await p;
            } finally {
                auth.close();
            }
        });
    });

    c.fn("setPIN", (t) => {
        t.it("sets initial PIN under PIN/UV auth protocols 1 and 2 using string and Uint8Array", async (a) => {
            for (const protocols of [[2], [1]]) {
                const s = new SoftFido({ protocols });
                const auth = new Authenticator(s.transport);
                try {
                    const pin = protocols[0] === 2 ? "init-pin-2" : enc.encode("init-pin-1");
                    await auth.setPIN(pin, { timeoutMs: 5000 });
                    a.expect(await auth.getPinRetries()).toEqual({ retries: 8 });
                    const cred = await auth.makeCredential({
                        clientDataHash: new Uint8Array(32),
                        rp: { id: RP },
                        user: TEST_USER,
                        pin: protocols[0] === 2 ? "init-pin-2" : "init-pin-1",
                    });
                    a.expect(cred.userVerified).toBe(true);
                    a.expect(s.violations).toEqual([]);
                } finally {
                    auth.close();
                }
            }
        });

        t.it("rejects invalid PIN arguments", async (a) => {
            const s = new SoftFido();
            const auth = new Authenticator(s.transport);
            try {
                for (const bad of ["123", "", "a".repeat(64), 1234, null]) {
                    let threw = false;
                    try {
                        await auth.setPIN(bad);
                    } catch {
                        threw = true;
                    }
                    a.expect(threw).toBe(true);
                }
                verify.hostileArgs(a, (x) => {
                    const p = auth.setPIN(x);
                    if (p && typeof p.catch === "function") p.catch(() => {});
                    return p;
                });
            } finally {
                auth.close();
            }
        });
    });

    c.fn("changePIN", (t) => {
        t.it("rotates PIN so old PIN fails PIN_INVALID and new PIN succeeds", async (a) => {
            const s = new SoftFido({ pin: "old-pin-1" });
            const auth = new Authenticator(s.transport);
            try {
                await auth.changePIN("old-pin-1", "new-pin-2", { timeoutMs: 5000 });
                await expectFidoCode(a, () => auth.makeCredential({
                    clientDataHash: new Uint8Array(32),
                    rp: { id: RP },
                    user: TEST_USER,
                    pin: "old-pin-1",
                }), "PIN_INVALID");
                const cred = await auth.makeCredential({
                    clientDataHash: new Uint8Array(32),
                    rp: { id: RP },
                    user: TEST_USER,
                    pin: "new-pin-2",
                });
                a.expect(cred.userVerified).toBe(true);
                a.expect(s.violations).toEqual([]);
            } finally {
                auth.close();
            }
        });

        t.it("rejects invalid PIN arguments", async (a) => {
            const s = new SoftFido({ pin: "1234" });
            const auth = new Authenticator(s.transport);
            try {
                for (const [cur, next] of [["", "5678"], ["1234", "56"], [1234, "5678"], ["1234", null]]) {
                    let threw = false;
                    try {
                        await auth.changePIN(cur, next);
                    } catch {
                        threw = true;
                    }
                    a.expect(threw).toBe(true);
                }
            } finally {
                auth.close();
            }
        });
    });

    c.fn("getCredentialMetadata", (t) => {
        t.it("tracks existing and remaining discoverable credentials", async (a) => {
            const s = new SoftFido({ pin: "123456", options: { credMgmt: true }, maxCreds: 10 });
            const auth = new Authenticator(s.transport);
            try {
                a.expect(await auth.getCredentialMetadata({ pin: "123456" })).toEqual({ existing: 0, remaining: 10 });
                await auth.makeCredential({
                    clientDataHash: new Uint8Array(32),
                    rp: { id: RP, name: "Example" },
                    user: TEST_USER,
                    residentKey: true,
                    pin: "123456",
                });
                a.expect(await auth.getCredentialMetadata({ pin: "123456" })).toEqual({ existing: 1, remaining: 9 });
                a.expect(s.violations).toEqual([]);
            } finally {
                auth.close();
            }
        });
    });

    c.fn("enumerateCredentials", (t) => {
        t.it("enumerates discoverable credentials with RP, user, publicKey, algorithm, and credProtect metadata", async (a) => {
            const s = new SoftFido({ pin: "123456", options: { credMgmt: true }, maxCreds: 8 });
            const auth = new Authenticator(s.transport);
            try {
                a.expect(await auth.enumerateCredentials({ pin: "123456" })).toEqual([]);
                const cred = await auth.makeCredential({
                    clientDataHash: new Uint8Array(32),
                    rp: { id: RP, name: "Example" },
                    user: TEST_USER,
                    residentKey: true,
                    pin: "123456",
                    extensions: { credProtect: 2 },
                });
                const list = await auth.enumerateCredentials({ pin: "123456" });
                a.expect(list).toHaveLength(1);
                a.expect(list[0].rpIdHash).toHaveLength(32);
                a.expect(list[0].rpId).toBe(RP);
                a.expect(list[0].credentialId).toEqual(cred.credentialId);
                a.expect(list[0].publicKey).toEqual(cred.publicKey);
                a.expect(list[0].algorithm).toBe(cred.algorithm);
                a.expect(list[0].user.name).toBe(TEST_USER.name);
                a.expect(list[0].user.displayName).toBe(TEST_USER.displayName);
                a.expect(list[0].credProtect).toBe(2);
                a.expect(s.violations).toEqual([]);
            } finally {
                auth.close();
            }
        });
    });

    c.fn("deleteCredential", (t) => {
        t.it("deletes a discoverable credential and updates metadata and enumeration", async (a) => {
            const s = new SoftFido({ pin: "123456", options: { credMgmt: true }, maxCreds: 8 });
            const auth = new Authenticator(s.transport);
            try {
                const c1 = await auth.makeCredential({
                    clientDataHash: new Uint8Array(32),
                    rp: { id: RP },
                    user: { id: Uint8Array.of(1), name: "u1" },
                    residentKey: true,
                    pin: "123456",
                });
                const c2 = await auth.makeCredential({
                    clientDataHash: new Uint8Array(32).fill(1),
                    rp: { id: "two.example" },
                    user: { id: Uint8Array.of(2), name: "u2" },
                    residentKey: true,
                    pin: "123456",
                });
                await auth.deleteCredential(c1.credentialId, { pin: "123456" });
                a.expect(await auth.getCredentialMetadata({ pin: "123456" })).toEqual({ existing: 1, remaining: 7 });
                const remaining = await auth.enumerateCredentials({ pin: "123456" });
                a.expect(remaining).toHaveLength(1);
                a.expect(remaining[0].credentialId).toEqual(c2.credentialId);
                a.expect(s.violations).toEqual([]);
            } finally {
                auth.close();
            }
        });

        t.it("rejects non-byte credentialId arguments", async (a) => {
            const s = new SoftFido({ pin: "123456", options: { credMgmt: true } });
            const auth = new Authenticator(s.transport);
            try {
                for (const bad of [null, "cred-id", 123, new Uint8Array(0)]) {
                    let threw = false;
                    try {
                        await auth.deleteCredential(bad, { pin: "123456" });
                    } catch {
                        threw = true;
                    }
                    a.expect(threw).toBe(true);
                }
            } finally {
                auth.close();
            }
        });
    });

    c.fn("cancel", (t) => {
        t.it("aborts an in-flight CTAP call with CANCELLED and is a safe no-op when idle", async (a) => {
            const s = new SoftFido({ hold: (code) => code === 1 });
            const auth = new Authenticator(s.transport);
            let timer = null;
            try {
                auth.cancel();
                const p = auth.makeCredential({
                    clientDataHash: new Uint8Array(32),
                    rp: { id: RP },
                    user: TEST_USER,
                    timeoutMs: 5000,
                });
                while (!s.pending) {
                    await new Promise((r) => {
                        timer = setTimeout(r, 2);
                    });
                    timer = null;
                }
                auth.cancel();
                await expectFidoCode(a, p, "CANCELLED");
            } finally {
                if (timer !== null) clearTimeout(timer);
                auth.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("marks the Authenticator closed idempotently and rejects subsequent calls", async (a) => {
            const s = new SoftFido();
            const auth = new Authenticator(s.transport);
            a.expect(auth.closed).toBe(false);
            auth.close();
            a.expect(auth.closed).toBe(true);
            auth.close();
            a.expect(auth.closed).toBe(true);

            let rejected = false;
            try {
                await auth.getInfo();
            } catch {
                rejected = true;
            }
            a.expect(rejected).toBe(true);
        });
    });

    c.fn("dispose", (t) => {
        t.it("closes via dispose() and Symbol.dispose", (a) => {
            const s1 = new SoftFido();
            const a1 = new Authenticator(s1.transport);
            a1.dispose();
            a.expect(a1.closed).toBe(true);

            const s2 = new SoftFido();
            const a2 = new Authenticator(s2.transport);
            a2[Symbol.dispose]();
            a.expect(a2.closed).toBe(true);
        });
    });

    c.fn("closed", (t) => {
        t.it("is readonly false while open and true once closed", (a) => {
            const s = new SoftFido();
            const auth = new Authenticator(s.transport);
            try {
                a.expect(auth.closed).toBe(false);
            } finally {
                auth.close();
            }
            a.expect(auth.closed).toBe(true);
        });
    });
});

m.run();

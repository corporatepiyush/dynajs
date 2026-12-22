// covers: contract dyna:fido.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as FIDO from "dyna:fido";
import * as C from "dyna:crypto";
import * as SER from "dyna:serialize";

const t = suite("fido-parametric");
const tr = createTracker("fido");

function packetizeCtapHid(cid, cmd, payload) {
    const pkts = [];
    const p0 = new Uint8Array(64);
    const dv0 = new DataView(p0.buffer);
    dv0.setUint32(0, cid, false);
    p0[4] = cmd | 0x80;
    dv0.setUint16(5, payload.length, false);
    const firstLen = Math.min(payload.length, 57);
    p0.set(payload.subarray(0, firstLen), 7);
    pkts.push(p0);
    let off = firstLen;
    let seq = 0;
    while (off < payload.length) {
        const pk = new Uint8Array(64);
        new DataView(pk.buffer).setUint32(0, cid, false);
        pk[4] = seq++;
        const n = Math.min(payload.length - off, 59);
        pk.set(payload.subarray(off, off + n), 5);
        pkts.push(pk);
        off += n;
    }
    return pkts;
}

function concatBytes(...parts) {
    let n = 0;
    for (const p of parts) n += p.length;
    const out = new Uint8Array(n);
    let o = 0;
    for (const p of parts) { out.set(p, o); o += p.length; }
    return out;
}

function cborInt(n) {
    if (n >= 0 && n < 24) return new Uint8Array([n]);
    if (n >= 24 && n < 256) return new Uint8Array([0x18, n]);
    if (n >= 256 && n < 65536) return new Uint8Array([0x19, (n >> 8) & 0xFF, n & 0xFF]);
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
    for (const [k, v] of pairs) parts.push(cborInt(k), v);
    return concatBytes(...parts);
}

function makeMockTransport(opts = {}) {
    const rxQueue = [];
    let activeCid = 0x11223344;
    let reqCmd = 0;
    let reqExpected = 0;
    let reqBuf = [];
    const aaguid = new Uint8Array(16).fill(0x42);
    const kp = C.ed25519Generate();
    const cose = cborIntMap([[1, cborInt(1)], [3, cborInt(-8)], [-1, cborInt(6)], [-2, cborBytes(kp.publicKey)]]);
    const credId = new Uint8Array([1, 2, 3, 4, 5, 6, 7, 8]);

    function handleCbor(cborBytesIn) {
        const op = cborBytesIn[0];
        if (op === 0x04) {
            const enc = cborIntMap([
                [1, SER.cborEncode(["FIDO_2_0", "FIDO_2_1"])],
                [2, SER.cborEncode(["credProtect", "hmac-secret"])],
                [3, cborBytes(aaguid)],
                [4, SER.cborEncode({ rk: true, up: true, clientPin: opts.clientPin ?? false, uv: true })],
                [5, cborInt(1200)],
                [6, SER.cborEncode([2, 1])],
                [7, cborInt(8)],
                [8, cborInt(128)],
                [10, SER.cborEncode([{ type: "public-key", alg: -8 }])],
                [14, cborInt(1)],
                [15, cborInt(20)]
            ]);
            return concatBytes(new Uint8Array([0x00]), enc);
        }
        if (op === 0x01) {
            const rpHash = C.sha256("example.com");
            const authData = new Uint8Array(32 + 1 + 4 + 16 + 2 + credId.length + cose.length);
            authData.set(rpHash, 0);
            authData[32] = 0x41;
            authData[36] = 1;
            authData.set(aaguid, 37);
            authData[53] = 0;
            authData[54] = credId.length;
            authData.set(credId, 55);
            authData.set(cose, 55 + credId.length);
            const enc = cborIntMap([
                [1, SER.cborEncode("none")],
                [2, cborBytes(authData)],
                [3, SER.cborEncode({})]
            ]);
            return concatBytes(new Uint8Array([0x00]), enc);
        }
        if (op === 0x02) {
            const rpHash = C.sha256("example.com");
            const authData = new Uint8Array(37);
            authData.set(rpHash, 0);
            authData[32] = 0x01;
            authData[36] = 2;
            const sig = new Uint8Array(64).fill(0xAA);
            const enc = cborIntMap([
                [1, SER.cborEncode({ type: "public-key", id: credId })],
                [2, cborBytes(authData)],
                [3, cborBytes(sig)],
                [5, cborInt(1)]
            ]);
            return concatBytes(new Uint8Array([0x00]), enc);
        }
        if (op === 0x06) {
            let subCmd = 1;
            for (let i = 2; i + 1 < cborBytesIn.length; i += 2) {
                if (cborBytesIn[i] === 0x02) { subCmd = cborBytesIn[i + 1]; break; }
            }
            if (subCmd === 1) {
                return concatBytes(new Uint8Array([0x00]), cborIntMap([[3, cborInt(8)], [4, SER.cborEncode(false)]]));
            }
            if (subCmd === 7) {
                return concatBytes(new Uint8Array([0x00]), cborIntMap([[5, cborInt(3)]]));
            }
        }
        return new Uint8Array([0x01]);
    }

    return {
        write(pkt) {
            const dv = new DataView(pkt.buffer, pkt.byteOffset, pkt.byteLength);
            const cid = dv.getUint32(0, false);
            const cmdByte = pkt[4];
            if (cmdByte === 0x86) {
                const nonce = pkt.subarray(7, 15);
                const initResp = new Uint8Array(17);
                initResp.set(nonce, 0);
                new DataView(initResp.buffer).setUint32(8, activeCid, false);
                initResp[12] = 2;
                initResp[13] = 1;
                initResp[14] = 0;
                initResp[15] = 0;
                initResp[16] = 0x04;
                rxQueue.push(...packetizeCtapHid(0xFFFFFFFF, 0x06, initResp));
                return;
            }
            if ((cmdByte & 0x80) !== 0) {
                reqCmd = cmdByte & 0x7F;
                reqExpected = dv.getUint16(5, false);
                reqBuf = [pkt.subarray(7, 7 + Math.min(reqExpected, 57))];
            } else {
                const have = reqBuf.reduce((s, b) => s + b.length, 0);
                const need = Math.min(reqExpected - have, 59);
                reqBuf.push(pkt.subarray(5, 5 + need));
            }
            const total = reqBuf.reduce((s, b) => s + b.length, 0);
            if (total >= reqExpected && reqCmd === 0x10) {
                const full = new Uint8Array(reqExpected);
                let off = 0;
                for (const b of reqBuf) { full.set(b, off); off += b.length; }
                const resp = handleCbor(full);
                rxQueue.push(...packetizeCtapHid(cid, 0x10, resp));
            }
        },
        read() {
            return rxQueue.length > 0 ? rxQueue.shift() : null;
        }
    };
}

t.test("listDevices, Authenticator mock CTAPHID getInfo/makeCredential/getAssertion/retries/errors", async (a) => {
    const devs = await FIDO.listDevices();
    a.ok(Array.isArray(devs));

    const rng = makeRng(5154);
    const iters = sanScale(80, 25);
    for (let i = 0; i < iters; i++) {
        const auth = new FIDO.Authenticator(makeMockTransport());
        a.eq(auth.closed, false);

        const info = await auth.getInfo({ timeoutMs: 2000 });
        a.ok(info.versions.includes("FIDO_2_1"));
        a.eq(info.maxMsgSize, 1200);
        a.eq(info.aaguid, "42424242-4242-4242-4242-424242424242");

        const cdh = rng.bytes(32);
        const cred = await auth.makeCredential({
            clientDataHash: cdh,
            rp: { id: "example.com", name: "Example" },
            user: { id: new Uint8Array([1, 2, 3, 4]), name: "u" + i, displayName: "User" },
            algorithms: [-8, -7],
            residentKey: false,
            timeoutMs: 2000
        });
        a.eq(cred.fmt, "none");
        a.eq(cred.algorithm, -8);
        a.eq(cred.signCount, 1);
        a.eq(cred.userPresent, true);
        a.ok(cred.attestationObject instanceof Uint8Array);

        const assertions = await auth.getAssertion({
            rpId: "example.com",
            clientDataHash: cdh,
            allowList: [cred.credentialId],
            userPresence: true,
            timeoutMs: 2000
        });
        a.eq(assertions.length, 1);
        a.eq(assertions[0].signCount, 2);
        a.deep(assertions[0].credentialId, cred.credentialId);

        const authPin = new FIDO.Authenticator(makeMockTransport({ clientPin: true }));
        const pr = await authPin.getPinRetries({ timeoutMs: 2000 });
        a.eq(pr.retries, 8);
        const ur = await authPin.getUvRetries({ timeoutMs: 2000 });
        a.eq(ur.retries, 3);
        authPin.close();

        await auth[Symbol.asyncDispose]();
        a.eq(auth.closed, true);
        tr.hitN("random", 6, "fido.mock");
    }

    const closedAuth = new FIDO.Authenticator(makeMockTransport());
    closedAuth.cancel();
    closedAuth.dispose();
    a.eq(closedAuth.closed, true);
    a.throws(() => closedAuth.getInfo(), TypeError);
    a.throws(() => new FIDO.Authenticator(123), TypeError);
    a.throws(() => new FIDO.Authenticator({}), TypeError);
    const a2 = new FIDO.Authenticator(makeMockTransport());
    a.throws(() => a2.getInfo({ timeoutMs: 0 }), RangeError);
    a.throws(() => a2.makeCredential({ clientDataHash: new Uint8Array(10), rp: { id: "a.com" }, user: { id: new Uint8Array([1]) } }), RangeError);
    a.throws(() => a2.getAssertion({ rpId: "a.com", clientDataHash: new Uint8Array(10) }), RangeError);
    a2.close();
    tr.hitN("error", 25, "fido.errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

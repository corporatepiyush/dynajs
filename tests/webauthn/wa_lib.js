// Shared fixtures for the dyna:webauthn suites: an independent CTAP2-canonical CBOR encoder, a DER/X.509 issuer, and a software
// authenticator that builds registrations (none, packed self and x5c, fido-u2f, apple, tpm, android-key) and assertions
// from the specification, never from the module under test. Oracle: the module accepts what this builds and every
// single-field mutation of it is refused with the code the field belongs to.
import * as C from "dyna:crypto";
import * as W from "dyna:webauthn";
import { base64Decode, base64URLEncode } from "dyna:encoding";

export const RP = "example.com";
export const ORIGIN = "https://example.com";
const enc = new TextEncoder();

export function cat(...parts) {
    const arrs = parts.map((p) => (p instanceof Uint8Array ? p : Uint8Array.from(p)));
    const out = new Uint8Array(arrs.reduce((n, a) => n + a.length, 0));
    let o = 0;
    for (const a of arrs) { out.set(a, o); o += a.length; }
    return out;
}
export const hex = (u) => [...u].map((b) => b.toString(16).padStart(2, "0")).join("");
export const unhex = (s) => Uint8Array.from(s.match(/../g) || [], (h) => parseInt(h, 16));
export const eqBytes = (a, b) => a.length === b.length && a.every((v, i) => v === b[i]);
export const u16 = (n) => [(n >> 8) & 255, n & 255];
export const u32 = (n) => [(n >>> 24) & 255, (n >>> 16) & 255, (n >>> 8) & 255, n & 255];

export class Raw { constructor(b) { this.b = b; } }
function head(major, v) {
    const m = major << 5;
    if (v < 24) return [m | v];
    if (v < 256) return [m | 24, v];
    if (v < 65536) return [m | 25, v >> 8, v & 255];
    if (v < 4294967296) return [m | 26, ...u32(v)];
    const b = BigInt(v);
    return [m | 27, ...Array.from({ length: 8 }, (_, i) => Number((b >> BigInt(56 - 8 * i)) & 255n))];
}
function ctapCmp(a, b) {
    const ma = a[0] >> 5, mb = b[0] >> 5;
    if (ma !== mb) return ma - mb;
    if (a.length !== b.length) return a.length - b.length;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return a[i] - b[i];
    return 0;
}
export function cbor(v, opts = {}) {
    if (v instanceof Raw) return v.b;
    if (v instanceof Uint8Array) return cat(head(2, v.length), v);
    if (typeof v === "string") { const b = enc.encode(v); return cat(head(3, b.length), b); }
    if (typeof v === "number") return cat(v >= 0 ? head(0, v) : head(1, -1 - v));
    if (typeof v === "boolean") return Uint8Array.of(v ? 0xf5 : 0xf4);
    if (v === null) return Uint8Array.of(0xf6);
    if (Array.isArray(v)) return cat(head(4, v.length), ...v.map((x) => cbor(x, opts)));
    const ent = v instanceof Map ? [...v] : Object.entries(v);
    const pairs = ent.map(([k, x]) => [cbor(k, opts), cbor(x, opts)]);
    if (!opts.unsorted) pairs.sort((p, q) => ctapCmp(p[0], q[0]));
    return cat(head(5, pairs.length), ...pairs.flat());
}

const tlv = (b, i) => {
    let l = b[i + 1], p = i + 2;
    if (l & 0x80) { const k = l & 0x7f; l = 0; for (let j = 0; j < k; j++) l = l * 256 + b[p++]; }
    return { tag: b[i], start: p, end: p + l };
};
export const pemDer = (pem) => base64Decode(pem.replace(/-----[A-Z ]+-----/g, "").replace(/\s+/g, ""));
const dlen = (n) => (n < 128 ? [n] : n < 256 ? [0x81, n] : n < 65536 ? [0x82, n >> 8, n & 255] : [0x83, n >> 16, (n >> 8) & 255, n & 255]);
export const der = (tag, ...content) => { const c = cat(...content); return cat(Array.isArray(tag) ? tag : [tag], dlen(c.length), c); };
export const seq = (...c) => der(0x30, ...c);
export const set = (...c) => der(0x31, ...c);
export const octets = (b) => der(0x04, b);
export const utf8 = (s) => der(0x0c, enc.encode(s));
export const boolean = (v) => der(0x01, [v ? 0xff : 0]);
export const derInt = (n) => {
    if (typeof n === "number") {
        const out = [];
        let v = n;
        do { out.unshift(v & 255); v = Math.floor(v / 256); } while (v > 0);
        if (out[0] & 0x80) out.unshift(0);
        return der(0x02, out);
    }
    return der(0x02, n);
};
export const enumerated = (n) => der(0x0a, [n]);
export const bitString = (b) => der(0x03, [0], b);
export const ctx = (n, ...c) => (n < 31 ? der(0xa0 | n, ...c) : der([0xbf, ...(n >= 128 ? [0x80 | (n >> 7), n & 127] : [n])], ...c));
export function oid(s) {
    const p = s.split(".").map(Number);
    const out = [p[0] * 40 + p[1]];
    for (const v of p.slice(2)) {
        const t = [v & 127];
        for (let x = v >> 7; x > 0; x >>= 7) t.unshift(0x80 | (x & 127));
        out.push(...t);
    }
    return der(0x06, out);
}

export const OIDS = { C: "2.5.4.6", O: "2.5.4.10", OU: "2.5.4.11", CN: "2.5.4.3", AAGUID: "1.3.6.1.4.1.45724.1.1.4", ANDROID: "1.3.6.1.4.1.11129.2.1.17",
    APPLE: "1.2.840.113635.100.8.2", BC: "2.5.29.19", EKU: "2.5.29.37", SAN: "2.5.29.17", AIK: "2.23.133.8.3", TPM_MFG: "2.23.133.2.1", TPM_PART: "2.23.133.2.2", TPM_FW: "2.23.133.2.3" };
export const name = (rdns) => seq(...rdns.map(([o, v]) => set(seq(oid(o), utf8(v)))));

const keyCache = new Map();
export function genKey(alg, fresh = false) {
    if (!fresh && keyCache.has(alg)) return keyCache.get(alg);
    let k;
    if (alg === -7 || alg === -35 || alg === -36) {
        const crv = alg === -7 ? 1 : alg === -35 ? 2 : 3, n = alg === -7 ? 32 : alg === -35 ? 48 : 66;
        const kp = C.ECDSA.generate(alg === -7 ? "P-256" : alg === -35 ? "P-384" : "P-521");
        const spki = pemDer(kp.publicKey), pt = spki.slice(spki.length - 1 - 2 * n);
        const md = alg === -7 ? "sha256" : alg === -35 ? "sha384" : "sha512";
        k = { alg, spki, x: pt.slice(1, 1 + n), y: pt.slice(1 + n), crv, n, priv: kp.privateKey, pub: kp.publicKey,
            cose: new Map([[1, 2], [3, alg], [-1, crv], [-2, pt.slice(1, 1 + n)], [-3, pt.slice(1 + n)]]), sign: (m) => C.ECDSA.sign(md, kp.privateKey, m, { format: "der" }) };
    } else if (alg === -8) {
        const kp = C.ed25519Generate();
        const spki = cat([0x30, 0x2a, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x70, 0x03, 0x21, 0], kp.publicKey);
        k = { alg, spki, x: kp.publicKey, cose: new Map([[1, 1], [3, -8], [-1, 6], [-2, kp.publicKey]]), sign: (m) => C.ed25519Sign(kp.privateKey, m) };
    } else {
        const kp = C.RSA.generate(2048);
        const spki = pemDer(kp.publicKey), outer = tlv(spki, 0), algid = tlv(spki, outer.start), bits = tlv(spki, algid.end), inner = tlv(spki, bits.start + 1);
        const ni = tlv(spki, inner.start), ei = tlv(spki, ni.end);
        let nb = spki.slice(ni.start, ni.end);
        while (nb[0] === 0) nb = nb.slice(1);
        const eb = spki.slice(ei.start, ei.end);
        const md = { [-257]: "sha256", [-258]: "sha384", [-259]: "sha512", [-37]: "sha256", [-38]: "sha384", [-39]: "sha512", [-65535]: "sha1" }[alg];
        const pss = alg >= -39 && alg <= -37;
        const saltLen = md === "sha256" ? 32 : md === "sha384" ? 48 : 64;
        k = { alg, spki, n: nb, e: eb, priv: kp.privateKey, pub: kp.publicKey, cose: new Map([[1, 3], [3, alg], [-1, nb], [-2, eb]]),
            sign: (m) => (pss ? C.RSA.signPSS(md, kp.privateKey, m, { saltLen }) : C.RSA.sign(md, kp.privateKey, m)) };
    }
    if (!fresh) keyCache.set(alg, k);
    return k;
}

export function pki() {
    const rootKey = C.ECDSA.generate("P-256");
    const rootName = name([[OIDS.C, "US"], [OIDS.O, "Test Root"], [OIDS.CN, "Test Root CA"]]);
    const rootSpki = pemDer(rootKey.publicKey);
    function issue({ subject, spki, exts = [], ca = false, version = 3, signer = rootKey, issuerName = rootName, notAfter = "400101000000Z", notBefore = "200101000000Z" }) {
        const extDers = exts.map((e) => seq(oid(e.oid), ...(e.critical ? [boolean(true)] : []), octets(e.value)));
        const tbs = seq(...(version === 3 ? [ctx(0, derInt(2))] : []), derInt(Math.floor(Math.random() * 1e9) + 1), seq(oid("1.2.840.10045.4.3.2")), issuerName,
            seq(der(0x17, enc.encode(notBefore)), der(0x17, enc.encode(notAfter))), subject, spki, ...(extDers.length ? [ctx(3, seq(...extDers))] : []));
        const sig = C.ECDSA.sign("sha256", signer.privateKey, tbs, { format: "der" });
        return seq(tbs, seq(oid("1.2.840.10045.4.3.2")), bitString(sig));
    }
    const rootCert = (() => {
        const tbs = seq(ctx(0, derInt(2)), derInt(1), seq(oid("1.2.840.10045.4.3.2")), rootName, seq(der(0x17, enc.encode("200101000000Z")), der(0x17, enc.encode("400101000000Z"))), rootName, rootSpki,
            ctx(3, seq(seq(oid(OIDS.BC), boolean(true), octets(seq(boolean(true)))))));
        return seq(tbs, seq(oid("1.2.840.10045.4.3.2")), bitString(C.ECDSA.sign("sha256", rootKey.privateKey, tbs, { format: "der" })));
    })();
    return { rootKey, rootCert, rootName, issue };
}

export const bcExt = (ca = false) => ({ oid: OIDS.BC, critical: true, value: seq(...(ca ? [boolean(true)] : [])) });
export const aaguidExt = (aaguid, critical = false) => ({ oid: OIDS.AAGUID, critical, value: octets(aaguid) });
export const AAGUID = Uint8Array.from({ length: 16 }, (_, i) => 0xa0 + i);
export const uuid = (b) => hex(b).replace(/^(.{8})(.{4})(.{4})(.{4})(.{12})$/, "$1-$2-$3-$4-$5");

export const sha = (alg, m) => ({ sha1: C.sha1, sha256: C.sha256, sha384: C.sha384, sha512: C.sha512 })[alg](m);
export const rpHash = (rp) => C.sha256(enc.encode(rp));

export function authData({ rpId = RP, flags = 0x45, signCount = 1, aaguid = AAGUID, credId, cose, ext }) {
    const parts = [rpHash(rpId), [flags], u32(signCount)];
    if (flags & 0x40) parts.push(aaguid, u16(credId.length), credId, cbor(cose));
    if (ext) parts.push(cbor(ext));
    return cat(...parts);
}

export function clientDataBytes({ type, challenge, origin = ORIGIN, crossOrigin, topOrigin, extra = {} }) {
    const o = { type, challenge: base64URLEncode(challenge), origin };
    if (crossOrigin !== undefined) o.crossOrigin = crossOrigin;
    if (topOrigin !== undefined) o.topOrigin = topOrigin;
    return enc.encode(JSON.stringify({ ...o, ...extra }));
}

export function tpmPubArea(key, nameAlg = 0x000b) {
    if (key.crv) return cat(u16(0x0023), u16(nameAlg), u32(0x00060472), u16(0), u16(0x0010), u16(0x0010), u16(key.crv === 1 ? 3 : key.crv === 2 ? 4 : 5), u16(0x0010), u16(key.x.length), key.x, u16(key.y.length), key.y);
    return cat(u16(0x0001), u16(nameAlg), u32(0x00060472), u16(0), u16(0x0010), u16(0x0010), u16(2048), u32(0), u16(key.n.length), key.n);
}
const NAMEALG = { 4: "sha1", 0x0b: "sha256", 0x0c: "sha384", 0x0d: "sha512" };
export function tpmCertInfo(pubArea, extra, nameAlg = 0x000b) {
    const name = cat(u16(nameAlg), sha(NAMEALG[nameAlg], pubArea));
    return cat(u32(0xff544347), u16(0x8017), u16(0), u16(extra.length), extra, new Uint8Array(17), new Uint8Array(8), u16(name.length), name, u16(0));
}

export function androidKeyDesc({ challenge, origin = 0, purposes = [2], allApps = false, tee = true, soft = false, version = 4 }) {
    const list = (on) => seq(...(on ? [ctx(1, der(0x31, ...purposes.map((p) => derInt(p)))), ...(allApps ? [ctx(600, der(0x05, []))] : []), ctx(702, derInt(origin))] : []));
    return seq(derInt(version), enumerated(1), derInt(41), enumerated(1), octets(challenge), octets(new Uint8Array(0)), list(soft), list(tee));
}

export class Reg {
    constructor(o = {}) {
        this.alg = o.alg ?? -7;
        this.fmt = o.fmt ?? "none";
        this.key = o.key ?? genKey(this.alg);
        this.rpId = o.rpId ?? RP;
        this.origin = o.origin ?? ORIGIN;
        this.challenge = o.challenge ?? W.generateChallenge();
        this.credId = o.credId ?? W.generateChallenge(32);
        this.aaguid = o.aaguid ?? AAGUID;
        this.flags = o.flags ?? 0x45;
        this.signCount = o.signCount ?? 0;
        this.type = o.type ?? "webauthn.create";
        this.cd = o.cd;
        this.crossOrigin = o.crossOrigin;
        this.topOrigin = o.topOrigin;
        this.extra = o.extra ?? {};
        this.ext = o.ext;
        this.coseOverride = o.cose;
        this.pki = o.pki ?? pki();
        this.packedSelf = o.packedSelf ?? false;
        this.stmtOverride = o.stmt;
        this.certHook = o.certHook;
        this.attAlg = o.attAlg ?? -7;
        this.opts = o;
    }
    get cose() { return this.coseOverride ?? this.key.cose; }
    get ad() { return this.adOverride ?? authData({ rpId: this.rpId, flags: this.flags, signCount: this.signCount, aaguid: this.aaguid, credId: this.credId, cose: this.cose, ext: this.ext }); }
    get cdBytes() { return this.cd ?? clientDataBytes({ type: this.type, challenge: this.challenge, origin: this.origin, crossOrigin: this.crossOrigin, topOrigin: this.topOrigin, extra: this.extra }); }
    get cdh() { return C.sha256(this.cdBytes); }
    signedData() { return cat(this.ad, this.cdh); }
    attKey() { return this._att ??= genKey(this.attAlg, true); }
    stmt() {
        if (this.stmtOverride) return this.stmtOverride;
        const P = this.pki, att = this.attKey(), msg = this.signedData();
        const hook = (c) => (this.certHook ? this.certHook(c) : c);
        switch (this.fmt) {
            case "none": return new Map();
            case "packed": {
                if (this.packedSelf) return new Map([["alg", this.alg], ["sig", this.key.sign(msg)]]);
                const cert = P.issue({ subject: name([[OIDS.C, "US"], [OIDS.O, "Test Maker"], [OIDS.OU, "Authenticator Attestation"], [OIDS.CN, "Test Key 1"]]), spki: att.spki, exts: hook([bcExt(false), aaguidExt(this.aaguid)]) });
                return new Map([["alg", this.attAlg], ["sig", att.sign(msg)], ["x5c", [cert]]]);
            }
            case "fido-u2f": {
                const cert = P.issue({ subject: name([[OIDS.CN, "U2F Attestation"]]), spki: att.spki, exts: hook([]) });
                const data = cat([0], rpHash(this.rpId), this.cdh, this.credId, [4], this.key.x, this.key.y);
                return new Map([["sig", att.sign(data)], ["x5c", [cert]]]);
            }
            case "apple": {
                const nonce = C.sha256(msg);
                const cert = P.issue({ subject: name([[OIDS.CN, "Apple Cred"]]), spki: this.key.spki, exts: hook([{ oid: OIDS.APPLE, critical: false, value: seq(ctx(1, octets(nonce))) }]) });
                return new Map([["x5c", [cert]]]);
            }
            case "android-key": {
                const cert = P.issue({ subject: name([[OIDS.CN, "Android Keystore Key"]]), spki: this.opts.certSpki ?? this.key.spki, exts: hook([{ oid: OIDS.ANDROID, critical: false, value: androidKeyDesc({ challenge: this.cdh, ...(this.opts.android ?? {}) }) }]) });
                return new Map([["alg", this.alg], ["sig", this.key.sign(msg)], ["x5c", [cert]]]);
            }
            case "tpm": {
                const hashName = { [-7]: "sha256", [-35]: "sha384", [-36]: "sha512", [-257]: "sha256", [-65535]: "sha1" }[this.attAlg];
                const pubArea = tpmPubArea(this.key), certInfo = tpmCertInfo(pubArea, sha(hashName, msg));
                const san = seq(ctx(4, name([[OIDS.TPM_MFG, "id:4E544300"], [OIDS.TPM_PART, "NPCT"], [OIDS.TPM_FW, "id:00010001"]])));
                const cert = P.issue({ subject: seq(), spki: att.spki, exts: hook([{ oid: OIDS.SAN, critical: true, value: san }, { oid: OIDS.EKU, critical: false, value: seq(oid(OIDS.AIK)) }, bcExt(false)]) });
                return new Map([["ver", "2.0"], ["alg", this.attAlg], ["x5c", [cert]], ["sig", att.sign(certInfo)], ["certInfo", certInfo], ["pubArea", pubArea]]);
            }
            default: throw new Error("unknown fmt " + this.fmt);
        }
    }
    build() {
        const clientDataJSON = this.cdBytes;
        const attestationObject = cbor(new Map([["fmt", this.fmt], ["attStmt", this.stmt()], ["authData", this.ad]]));
        return { clientDataJSON, attestationObject };
    }
    options(extra = {}) { return { challenge: this.challenge, origin: this.origin, rpId: this.rpId, ...extra }; }
}

export class Auth {
    constructor(o = {}) {
        this.key = o.key ?? genKey(o.alg ?? -7);
        this.rpId = o.rpId ?? RP;
        this.origin = o.origin ?? ORIGIN;
        this.challenge = o.challenge ?? W.generateChallenge();
        this.flags = o.flags ?? 0x05;
        this.signCount = o.signCount ?? 5;
        this.type = o.type ?? "webauthn.get";
        this.crossOrigin = o.crossOrigin;
        this.topOrigin = o.topOrigin;
        this.extra = o.extra ?? {};
        this.ext = o.ext;
        this.cd = o.cd;
        this.adOverride = o.ad;
    }
    get ad() { return this.adOverride ?? authData({ rpId: this.rpId, flags: this.flags, signCount: this.signCount, ext: this.ext }); }
    get cdBytes() { return this.cd ?? clientDataBytes({ type: this.type, challenge: this.challenge, origin: this.origin, crossOrigin: this.crossOrigin, topOrigin: this.topOrigin, extra: this.extra }); }
    build() { const ad = this.ad, cd = this.cdBytes; return { clientDataJSON: cd, authenticatorData: ad, signature: this.key.sign(cat(ad, C.sha256(cd))) }; }
    options(extra = {}) { return { challenge: this.challenge, origin: this.origin, rpId: this.rpId, credential: { publicKey: cbor(this.key.cose), signCount: 1 }, ...extra }; }
}

export function wcode(a, fn, code, msg) {
    try { fn(); a.fail ? a.fail(msg) : a.ok(false, (msg || code) + ": did not throw"); }
    catch (e) { a.ok(e && e.name === "WebAuthnError" && e.code === code, (msg || "") + " expected " + code + " got " + (e && e.name) + " " + (e && e.code) + " " + (e && e.message)); }
}

export const FIXED = { challenge: new Uint8Array(32).fill(0x11), credId: new Uint8Array(32).fill(0x22) };

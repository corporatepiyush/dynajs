// A software CTAP 2.3 authenticator behind the dyna:fido transport seam, written from the specification and never from the
// module: its own CTAPHID reassembly, CBOR decoder, AES-256-CBC and PIN/UV auth protocol two (HKDF via dyna:crypto). It
// records every command and refuses nothing silently: a request that is not CTAP2 canonical CBOR lands in `violations`.
import * as C from "dyna:crypto";
import { base64Encode } from "dyna:encoding";
import { cbor, cat, genKey, pemDer, authData } from "../webauthn/wa_lib.js";

const enc = new TextEncoder();
const dec = new TextDecoder();
export const same = (a, b) => a.length === b.length && a.every((v, i) => v === b[i]);
export const sha = (m) => C.sha256(typeof m === "string" ? enc.encode(m) : m);
export const mac = (key, msg) => C.hmac("sha256", key, msg);

export function decode(b, pos = { i: 0 }) {
    const first = b[pos.i++], major = first >> 5;
    let v = first & 31;
    if (v >= 24) {
        const n = 1 << (v - 24);
        v = 0;
        for (let k = 0; k < n; k++) v = v * 256 + b[pos.i++];
    }
    if (major === 0) return v;
    if (major === 1) return -1 - v;
    if (major === 2 || major === 3) {
        const s = b.slice(pos.i, pos.i + v);
        pos.i += v;
        return major === 2 ? s : dec.decode(s);
    }
    if (major === 4) return Array.from({ length: v }, () => decode(b, pos));
    if (major === 5) {
        const m = new Map();
        for (let k = 0; k < v; k++) { const key = decode(b, pos); m.set(key, decode(b, pos)); }
        return m;
    }
    return first === 0xf5 ? true : first === 0xf4 ? false : null;
}

const xt = (a) => ((a << 1) ^ (a & 0x80 ? 0x1b : 0)) & 255;
const gmul = (a, b) => { let r = 0; for (; b; b >>= 1, a = xt(a)) if (b & 1) r ^= a; return r; };
const SBOX = new Uint8Array(256), INV = new Uint8Array(256);
for (let p = 1, q = 1, k = 0; k < 255; k++) {
    p = p ^ xt(p);
    q ^= q << 1; q ^= q << 2; q ^= q << 4; q &= 255;
    if (q & 0x80) q ^= 0x09;
    const r = (n) => ((q << n) | (q >> (8 - n))) & 255;
    SBOX[p] = q ^ r(1) ^ r(2) ^ r(3) ^ r(4) ^ 0x63;
}
SBOX[0] = 0x63;
for (let i = 0; i < 256; i++) INV[SBOX[i]] = i;

function expand(key) {
    const w = new Uint8Array(240);
    w.set(key);
    for (let i = 32, rcon = 1; i < 240; i += 4) {
        let t = w.slice(i - 4, i);
        if (i % 32 === 0) { t = Uint8Array.of(SBOX[t[1]] ^ rcon, SBOX[t[2]], SBOX[t[3]], SBOX[t[0]]); rcon = xt(rcon); }
        else if (i % 32 === 16) t = t.map((x) => SBOX[x]);
        for (let k = 0; k < 4; k++) w[i + k] = w[i - 32 + k] ^ t[k];
    }
    return w;
}
const ark = (s, w, r) => { for (let i = 0; i < 16; i++) s[i] ^= w[16 * r + i]; };
const shift = (s, dir) => { const c = s.slice(); for (let col = 0; col < 4; col++) for (let row = 1; row < 4; row++) s[4 * col + row] = c[4 * ((col + dir * row + 4) % 4) + row]; };
const mix = (s, m) => {
    for (let c = 0; c < 16; c += 4) {
        const a = s.slice(c, c + 4);
        for (let r = 0; r < 4; r++) s[c + r] = gmul(a[0], m[(4 - r) % 4]) ^ gmul(a[1], m[(5 - r) % 4]) ^ gmul(a[2], m[(6 - r) % 4]) ^ gmul(a[3], m[(7 - r) % 4]);
    }
};
export function aesEncryptBlock(key, block) {
    const w = expand(key), s = block.slice();
    ark(s, w, 0);
    for (let r = 1; r <= 14; r++) {
        for (let i = 0; i < 16; i++) s[i] = SBOX[s[i]];
        shift(s, 1);
        if (r < 14) mix(s, [2, 3, 1, 1]);
        ark(s, w, r);
    }
    return s;
}
export function aesDecryptBlock(key, block) {
    const w = expand(key), s = block.slice();
    ark(s, w, 14);
    for (let r = 13; r >= 0; r--) {
        shift(s, -1);
        for (let i = 0; i < 16; i++) s[i] = INV[s[i]];
        ark(s, w, r);
        if (r > 0) mix(s, [14, 11, 13, 9]);
    }
    return s;
}
export function cbcEncrypt(key, iv, data) {
    const out = new Uint8Array(data.length);
    let prev = iv;
    for (let o = 0; o < data.length; o += 16) {
        prev = aesEncryptBlock(key, data.slice(o, o + 16).map((v, i) => v ^ prev[i]));
        out.set(prev, o);
    }
    return out;
}
export function cbcDecrypt(key, iv, data) {
    const out = new Uint8Array(data.length);
    let prev = iv;
    for (let o = 0; o < data.length; o += 16) {
        const c = data.slice(o, o + 16);
        out.set(aesDecryptBlock(key, c).map((v, i) => v ^ prev[i]), o);
        prev = c;
    }
    return out;
}

const SPKI_P256 = [0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce,
    0x3d, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00, 0x04];
const p256Pem = (x, y) => "-----BEGIN PUBLIC KEY-----\n" + base64Encode(cat(SPKI_P256, x, y)) + "\n-----END PUBLIC KEY-----\n";

export function packets(cid, cmd, data) {
    const out = [];
    const first = new Uint8Array(64);
    first.set([(cid >>> 24) & 255, (cid >>> 16) & 255, (cid >>> 8) & 255, cid & 255, 0x80 | cmd, data.length >> 8, data.length & 255]);
    first.set(data.subarray(0, 57), 7);
    out.push(first);
    for (let off = 57, seq = 0; off < data.length; off += 59, seq++) {
        const p = new Uint8Array(64);
        p.set([(cid >>> 24) & 255, (cid >>> 16) & 255, (cid >>> 8) & 255, cid & 255, seq]);
        p.set(data.subarray(off, off + 59), 5);
        out.push(p);
    }
    return out;
}

export class SoftFido {
    constructor(o = {}) {
        this.o = o;
        this.pin = o.pin ?? null;
        this.retries = o.retries ?? 8;
        this.uvRetries = o.uvRetries ?? 3;
        this.powerCycle = o.powerCycle ?? false;
        this.queue = [];
        this.log = [];
        this.violations = [];
        this.cids = new Set();
        this.nextCid = 0x11223344;
        this.partial = null;
        this.credentials = [];
        this.token = null;
        this.tokenProto = 0;
        this.pending = null;
        this.nextAssertions = [];
        this.cmRps = [];
        this.cmCreds = [];
        this.cancels = 0;
        this.reads = 0;
        this.writes = 0;
        this.tokensIssued = [];
        this.transport = {
            read: (ms) => this.read(ms),
            write: (p) => this.write(p),
        };
    }

    read(ms) {
        this.reads++;
        if (this.o.onRead) { const r = this.o.onRead(this, ms); if (r !== undefined) return r; }
        if (this.queue.length) { const p = this.queue.shift(); return this.o.sync ? p : this.o.defer ? new Promise((r) => setTimeout(() => r(p), 1)) : Promise.resolve(p); }
        if (this.pending && this.o.keepalive) { return new Promise((r) => setTimeout(() => r(this.pending ? packets(this.pending.cid, 0x3b, Uint8Array.of(2))[0] : null), 2)); }
        return new Promise((r) => setTimeout(() => r(null), Math.min(ms, 2)));
    }

    write(p) {
        this.writes++;
        if (!(p instanceof Uint8Array) || p.length !== 64) { this.violations.push("write: not a 64-byte Uint8Array"); return; }
        if (this.o.onWrite) this.o.onWrite(this, p);
        const cid = ((p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]) >>> 0;
        if (p[4] & 0x80) {
            const total = (p[5] << 8) | p[6];
            this.partial = { cid, cmd: p[4] & 0x7f, total, seq: 0, buf: Array.from(p.subarray(7, 7 + Math.min(total, 57))) };
        } else {
            const m = this.partial;
            if (!m || m.cid !== cid || p[4] !== m.seq) { this.violations.push("write: bad continuation"); return; }
            m.seq++;
            m.buf.push(...p.subarray(5, 5 + Math.min(m.total - m.buf.length, 59)));
        }
        const m = this.partial;
        if (m.buf.length === m.total) { this.partial = null; this.message(m.cid, m.cmd, Uint8Array.from(m.buf)); }
    }

    send(cid, cmd, data) {
        if (this.o.noise) {
            this.queue.push(...packets(0x0badf00d, 0x10, new Uint8Array(200).fill(7)));
            this.queue.push(packets(cid, 0x3b, Uint8Array.of(1))[0]);
        }
        let pk = packets(cid, cmd, data);
        if (this.o.packets) pk = this.o.packets(pk, cmd, this);
        this.queue.push(...pk);
    }

    message(cid, cmd, data) {
        if (cmd === 0x06) {
            const newCid = this.nextCid++;
            this.cids.add(newCid);
            const reply = (nonce) => cat(nonce, [(newCid >>> 24) & 255, (newCid >>> 16) & 255, (newCid >>> 8) & 255, newCid & 255], [2, 1, 2, 3, this.o.caps ?? 0x05]);
            if (this.o.noise) this.queue.push(...packets(cid, 0x06, reply(new Uint8Array(8).fill(0xee))));
            this.queue.push(...packets(cid, 0x06, reply(data.slice(0, 8))));
            return;
        }
        if (!this.cids.has(cid)) { this.violations.push("message on a channel never allocated"); return; }
        if (cmd === 0x11) {
            this.cancels++;
            if (this.pending) { const c = this.pending.cid; this.pending = null; this.queue.length = 0; this.send(c, 0x10, Uint8Array.of(0x2d)); }
            return;
        }
        if (cmd !== 0x10) { this.violations.push("unexpected CTAPHID command " + cmd); return; }
        const code = data[0];
        const req = data.length > 1 ? decode(data, { i: 1 }) : new Map();
        if (data.length > 1 && !same(cbor(req), data.slice(1))) this.violations.push("command " + code + " is not canonical CBOR");
        this.log.push({ code, req, size: data.length });
        if (this.o.hold && this.o.hold(code, req)) { this.pending = { cid, code, req }; return; }
        this.answer(cid, code, req);
    }

    touch() {
        const p = this.pending;
        this.pending = null;
        if (p) this.answer(p.cid, p.code, p.req);
    }

    answer(cid, code, req) {
        let reply = this.command(code, req);
        if (this.o.respond) reply = this.o.respond(code, reply, req, this) ?? reply;
        const bytes = reply instanceof Uint8Array ? reply : typeof reply === "number" ? Uint8Array.of(reply) : cat([0], cbor(reply));
        this.send(cid, 0x10, bytes);
    }

    info() {
        const options = { rk: true, up: true, clientPin: this.pin !== null, pinUvAuthToken: true, ...this.o.options };
        for (const k of Object.keys(options)) if (options[k] === undefined) delete options[k];
        const m = new Map([[1, this.o.versions ?? ["FIDO_2_0", "FIDO_2_1"]], [2, this.o.extensions ?? ["hmac-secret"]], [3, this.o.aaguid ?? new Uint8Array(16).fill(0xab)],
            [4, options], [5, this.o.maxMsg ?? 2048], [6, this.o.protocols ?? [2, 1]], [9, ["usb"]],
            [10, [{ alg: -8, type: "public-key" }, { alg: -7, type: "public-key" }]], [13, this.o.minPin ?? 4], [14, 7], [20, this.o.maxCreds ?? 25]]);
        if (this.o.maxList !== undefined) m.set(7, this.o.maxList);
        if (this.o.maxId !== undefined) m.set(8, this.o.maxId);
        if (this.o.info) this.o.info(m);
        return m;
    }

    command(code, req) {
        if (code === 4) return this.info();
        if (code === 6) return this.clientPin(req);
        if (code === 1) return this.make(req);
        if (code === 2) return this.assert(req);
        if (code === 8) return this.nextAssertions.length ? this.nextAssertions.shift() : 0x30;
        if (code === 0x0a || code === 0x41) return this.credMgmt(code, req);
        return 0x01;
    }

    kdfProto(proto, peer) {
        if (!this.agreement || !peer || peer.get(1) !== 2 || peer.get(3) !== -25 || peer.get(-1) !== 1) return null;
        const z = C.ECDH.derive(this.agreement.privateKey, p256Pem(peer.get(-2), peer.get(-3)));
        if (proto === 1) {
            const k = sha(z);
            return { hmacKey: k, aesKey: k, enc: (pt, ivSeed) => cbcEncrypt(k, new Uint8Array(16), pt),
                dec: (ct) => ct.length && ct.length % 16 === 0 ? cbcDecrypt(k, new Uint8Array(16), ct) : null,
                mac: (key, msg) => mac(key, msg).slice(0, 16), macLen: 16 };
        }
        const salt = new Uint8Array(32);
        const hmacKey = C.hkdf({ key: z, salt, info: "CTAP2 HMAC key" });
        const aesKey = C.hkdf({ key: z, salt, info: "CTAP2 AES key" });
        return { hmacKey, aesKey, enc: (pt, ivSeed) => { const iv = ivSeed.slice(0, 16); return cat(iv, cbcEncrypt(aesKey, iv, pt)); },
            dec: (ct) => ct.length >= 32 && ct.length % 16 === 0 ? cbcDecrypt(aesKey, ct.slice(0, 16), ct.slice(16)) : null,
            mac: (key, msg) => mac(key, msg), macLen: 32 };
    }

    protoMac(proto, key, msg) {
        const full = mac(key, msg);
        return proto === 1 ? full.slice(0, 16) : full;
    }

    clientPin(req) {
        const sub = req.get(2), proto = req.get(1);
        const sup = this.o.protocols ?? [2, 1];
        if (!sup.includes(proto)) return 0x02;
        if (sub === 1) return new Map([[3, this.retries], ...(this.powerCycle ? [[4, true]] : [])]);
        if (sub === 7) return new Map([[5, this.uvRetries]]);
        if (sub === 2) {
            this.agreement = C.ECDH.generate("P-256");
            const spki = pemDer(this.agreement.publicKey), pt = spki.slice(spki.length - 64);
            return new Map([[1, new Map([[1, 2], [3, -25], [-1, 1], [-2, pt.slice(0, 32)], [-3, pt.slice(32)]])]]);
        }
        if (![3, 4, 5, 6, 9].includes(sub)) return 0x3e;
        const kdf = this.kdfProto(proto, req.get(3));
        if (!kdf) return 0x02;
        if (sub === 3 || sub === 4) {
            const newEnc = req.get(5), auth = req.get(4), oldEnc = req.get(6);
            if (!newEnc || !auth || auth.length !== kdf.macLen) return 0x02;
            if (sub === 3 && this.pin !== null) return 0x30;
            if (sub === 4 && this.pin === null) return 0x35;
            if (sub === 4 && !oldEnc) return 0x02;
            const macIn = sub === 4 ? cat(newEnc, oldEnc) : newEnc;
            if (!same(auth, kdf.mac(kdf.hmacKey, macIn))) return 0x33;
            if (sub === 4) {
                if (this.retries === 0) return 0x32;
                const oldDec = kdf.dec(oldEnc);
                if (!oldDec || oldDec.length !== 16) return 0x02;
                if (!same(oldDec, sha(this.pin).slice(0, 16))) { this.retries--; return this.retries ? 0x31 : 0x32; }
            }
            const padded = kdf.dec(newEnc);
            if (!padded || padded.length !== 64) return 0x02;
            const zero = padded.indexOf(0);
            const raw = zero >= 0 ? padded.subarray(0, zero) : padded;
            if (raw.length < (this.o.minPin ?? 4) || raw.length > 63) return 0x37;
            this.pin = dec.decode(raw);
            this.retries = 8;
            return 0x00;
        }
        if (sub === 5 && (req.has(9) || req.has(10))) return 0x02;
        if (sub !== 5 && !req.get(9)) return 0x02;
        if (sub === 6 && this.uvRetries === 0) return 0x3c;
        if (sub !== 6) {
            const e = req.get(6);
            if (!e) return 0x02;
            const got = kdf.dec(e);
            if (!got || got.length !== 16) return 0x02;
            if (this.retries === 0) return 0x32;
            if (this.pin === null) return 0x35;
            if (!same(got, sha(this.pin).slice(0, 16))) { this.retries--; return this.retries ? 0x31 : 0x32; }
            this.retries = 8;
        }
        this.shared = cat(kdf.hmacKey, kdf.aesKey);
        this.token = C.sha256(cat(enc.encode("token"), [this.tokensIssued.length], this.shared));
        this.tokenProto = proto;
        this.permissions = sub === 5 ? 3 : req.get(9);
        this.tokenRp = req.get(10) ?? null;
        this.tokensIssued.push(sub);
        return new Map([[2, kdf.enc(this.token, this.token.slice(3, 19))]]);
    }

    verified(param, proto, cdh, perm, rp) {
        if (!param) return null;
        if (proto !== this.tokenProto || !this.token || !same(param, this.protoMac(proto, this.token, cdh))) return 0x33;
        if (!(this.permissions & perm) || (this.tokenRp !== null && this.tokenRp !== rp)) return 0x33;
        return true;
    }

    make(req) {
        const cdh = req.get(1), rp = req.get(2), user = req.get(3), exts = req.get(6), opts = req.get(7) ?? new Map();
        const uv = this.verified(req.get(8), req.get(9), cdh, 1, rp.get("id"));
        if (typeof uv === "number") return uv;
        if (!uv && !opts.get("uv") && this.pin !== null && !this.o.noUvNeeded) return 0x36;
        for (const d of req.get(5) ?? []) if (this.credentials.some((c) => c.rpId === rp.get("id") && same(c.id, d.get("id")))) return 0x19;
        const supported = this.o.algs ?? [-8, -7];
        const pick = req.get(4).find((p) => supported.includes(p.get("alg")));
        if (!pick) return 0x26;
        const alg = pick.get("alg");
        const key = alg === -8 || alg === -7 ? genKey(alg, true)
            : { cose: new Map([[1, 7], [3, alg], [-1, new Uint8Array(alg === -49 ? 1952 : 1312).fill(3)]]), sign: () => new Uint8Array(64).fill(1) };
        const n = this.credentials.length;
        const id = this.o.credId ?? C.sha256(cat(enc.encode("cred"), [n, n >> 8]));
        const extOut = new Map();
        if (exts instanceof Map) {
            if (exts.has("credProtect")) extOut.set("credProtect", exts.get("credProtect"));
            if (exts.get("hmac-secret")) extOut.set("hmac-secret", true);
            if (exts.get("minPinLength")) extOut.set("minPinLength", this.o.minPin ?? 4);
        }
        const credProtect = exts instanceof Map ? exts.get("credProtect") : undefined;
        this.credentials.push({ id, rpId: rp.get("id"), rpName: rp.get("name"), user, key, alg, count: 0, rk: !!opts.get("rk"),
            credProtect, hmacKey: C.sha256(cat(enc.encode("hmac"), id)) });
        const flags = this.o.flags ?? ((uv || opts.get("uv") ? 0x45 : 0x41) | (extOut.size ? 0x80 : 0));
        let ad = authData({ rpId: this.o.rpId ?? rp.get("id"), flags, signCount: 0, aaguid: new Uint8Array(16).fill(0xab), credId: id, cose: key.cose });
        if (extOut.size) ad = cat(ad, cbor(extOut));
        const out = new Map([[1, this.o.fmt ?? "packed"], [2, ad]]);
        if ((this.o.fmt ?? "packed") === "packed") out.set(3, { alg, sig: key.sign(cat(ad, cdh)) });
        return out;
    }

    assert(req) {
        const rpId = req.get(1), cdh = req.get(2), allow = req.get(3), exts = req.get(4), opts = req.get(5) ?? new Map();
        const uv = this.verified(req.get(6), req.get(7), cdh, 2, rpId);
        if (typeof uv === "number") return uv;
        const found = this.credentials.filter((c) => c.rpId === rpId && (allow ? allow.some((d) => same(d.get("id"), c.id)) : c.rk));
        if (!found.length) return 0x2e;
        let hsEnc = null;
        if (exts instanceof Map && exts.get("hmac-secret") instanceof Map) {
            const hs = exts.get("hmac-secret"), p = hs.get(4) ?? 1;
            const kdf = this.kdfProto(p, hs.get(1));
            const sEnc = hs.get(2), sAuth = hs.get(3);
            if (!kdf || !sEnc || !sAuth || !same(sAuth, kdf.mac(kdf.hmacKey, sEnc))) return 0x33;
            const salts = kdf.dec(sEnc);
            if (!salts || (salts.length !== 32 && salts.length !== 64)) return 0x02;
            const o1 = mac(found[0].hmacKey, salts.subarray(0, 32));
            const plain = salts.length === 64 ? cat(o1, mac(found[0].hmacKey, salts.subarray(32, 64))) : o1;
            hsEnc = kdf.enc(plain, sha(cat(o1, [0x42])));
        }
        const up = opts.get("up") !== false;
        const one = (c, first) => {
            const flags = this.o.flags ?? ((up ? 0x01 : 0) | (uv || opts.get("uv") ? 0x04 : 0) | (first && hsEnc ? 0x80 : 0));
            let ad = authData({ rpId: this.o.rpId ?? rpId, flags, signCount: ++c.count });
            if (first && hsEnc) ad = cat(ad, cbor(new Map([["hmac-secret", hsEnc]])));
            const out = new Map();
            if (!(this.o.omitCredential && allow && allow.length === 1)) out.set(1, new Map([["id", this.o.wrongId ?? c.id], ["type", "public-key"]]));
            out.set(2, ad);
            out.set(3, c.key.sign(cat(ad, cdh)));
            if (!allow) out.set(4, c.user);
            if (first && !allow && found.length > 1) out.set(5, this.o.count ?? found.length);
            return out;
        };
        this.nextAssertions = (allow ? [] : found.slice(1)).map((c) => one(c, false));
        return one(found[0], true);
    }

    credMgmt(code, req) {
        const opts = this.o.options ?? {};
        if (code === 0x0a && !opts.credMgmt) return 0x01;
        if (code === 0x41 && !opts.credentialMgmtPreview) return 0x01;
        const sub = req.get(1), params = req.get(2);
        if ([1, 2, 4, 6].includes(sub)) {
            const auth = req.get(4), proto = req.get(3);
            const msg = params ? cat([sub], cbor(params)) : Uint8Array.of(sub);
            if (proto !== this.tokenProto || !this.token || !auth || !same(auth, this.protoMac(proto, this.token, msg))) return 0x33;
            if (!(this.permissions & 4)) return 0x40;
        }
        const rks = this.credentials.filter((c) => c.rk);
        if (sub === 1) {
            const cap = this.o.maxCreds ?? 25;
            return new Map([[1, rks.length], [2, Math.max(0, cap - rks.length)]]);
        }
        if (sub === 2) {
            const byRp = new Map();
            for (const c of rks) if (!byRp.has(c.rpId)) byRp.set(c.rpId, c);
            this.cmRps = [...byRp.values()].map((c) => {
                const rp = new Map([["id", c.rpId]]);
                if (c.rpName) rp.set("name", c.rpName);
                return new Map([[3, rp], [4, sha(c.rpId)]]);
            });
            if (!this.cmRps.length) return 0x2e;
            const first = this.cmRps.shift();
            first.set(5, this.cmRps.length + 1);
            return first;
        }
        if (sub === 3) return this.cmRps.length ? this.cmRps.shift() : 0x2e;
        if (sub === 4) {
            const rh = params?.get(1);
            if (!rh) return 0x02;
            const list = rks.filter((c) => same(sha(c.rpId), rh));
            if (!list.length) return 0x2e;
            this.cmCreds = list.map((c) => {
                const m = new Map([[6, c.user], [7, new Map([["id", c.id], ["type", "public-key"]])], [8, c.key.cose]]);
                if (c.credProtect) m.set(10, c.credProtect);
                return m;
            });
            const first = this.cmCreds.shift();
            first.set(9, this.cmCreds.length + 1);
            return first;
        }
        if (sub === 5) return this.cmCreds.length ? this.cmCreds.shift() : 0x2e;
        if (sub === 6) {
            const id = params?.get(2)?.get("id");
            if (!id) return 0x02;
            const idx = this.credentials.findIndex((c) => same(c.id, id));
            if (idx < 0) return 0x2e;
            this.credentials.splice(idx, 1);
            return 0x00;
        }
        return 0x3e;
    }
}

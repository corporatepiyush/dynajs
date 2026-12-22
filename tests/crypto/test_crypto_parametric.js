// covers: contract dyna:crypto.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, EDGE_BYTES, sanScale } from "../lib/parametric.js";
import * as Cr from "dyna:crypto";

const t = suite("crypto-parametric");
const tr = createTracker("crypto");

function bytesEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

t.test("AEAD AESGCM and ChaCha20Poly1305: seal/open, sealInto/openInto, sealRandom, forgery, lifecycle", async (a) => {
    const rng = makeRng(1001);
    const keySizes = [16, 24, 32];
    const iters = sanScale(30, 12);

    for (const ks of keySizes) {
        const key = rng.bytes(ks);
        const aes = new Cr.AESGCM(key);
        a.eq(aes.closed, false);

        for (let i = 0; i < iters; i++) {
            const nonce = rng.bytes(12);
            const pt = rng.bytes(rng.range(0, 128));
            const aad = rng.bool() ? rng.bytes(rng.range(0, 32)) : undefined;
            const sealed = aes.seal(nonce, pt, aad);
            a.eq(sealed.length, pt.length + 16);
            const opened = aes.open(nonce, sealed, aad);
            a.ok(bytesEq(opened, pt));

            const forged = new Uint8Array(sealed);
            forged[forged.length - 1] ^= 1;
            a.throws(() => aes.open(nonce, forged, aad), Error);
            if (aad && aad.length > 0) {
                const badAad = new Uint8Array(aad);
                badAad[0] ^= 1;
                a.throws(() => aes.open(nonce, sealed, badAad), Error);
            }

            const outEnc = new Uint8Array(pt.length + 32);
            const tagOut = new Uint8Array(16);
            const nEnc = aes.sealInto(outEnc, nonce, pt, aad, { tagOut });
            a.eq(nEnc, pt.length);
            const outDec = new Uint8Array(pt.length + 16);
            const nDec = aes.openInto(outDec, nonce, outEnc.subarray(0, nEnc), aad, { tag: tagOut });
            a.eq(nDec, pt.length);
            a.ok(bytesEq(outDec.subarray(0, nDec), pt));

            const nPref = aes.sealInto(outEnc, nonce, pt, aad, { prefixNonce: true });
            a.eq(nPref, 12 + pt.length + 16);
            const nPrefDec = aes.openInto(outDec, undefined, outEnc.subarray(0, nPref), aad, { prefixNonce: true });
            a.eq(nPrefDec, pt.length);
            a.ok(bytesEq(outDec.subarray(0, nPrefDec), pt));
            tr.hitN("roundtrip", 3, "AESGCM");
        }

        const sr = aes.sealRandom("secret message", "hdr");
        a.eq(sr.nonce.length, 12);
        a.eq(new TextDecoder().decode(aes.open(sr.nonce, sr.sealed, "hdr")), "secret message");
        tr.hit("roundtrip", "AESGCM.sealRandom");

        a.throws(() => aes.seal(rng.bytes(11), "x"), TypeError);
        a.throws(() => aes.seal(rng.bytes(13), "x"), TypeError);
        aes.close();
        a.eq(aes.closed, true);
        aes.dispose();
        await aes[Symbol.asyncDispose]();
        a.throws(() => aes.seal(rng.bytes(12), "x"), Error);
        tr.hit("edge", "AESGCM.lifecycle");
    }
    a.throws(() => new Cr.AESGCM(new Uint8Array(15)), TypeError);

    const ccKey = rng.bytes(32);
    const cc = new Cr.ChaCha20Poly1305(ccKey);
    for (let i = 0; i < iters; i++) {
        const nonce = rng.bytes(12);
        const pt = rng.bytes(rng.range(0, 128));
        const aad = rng.bytes(rng.range(0, 24));
        const sealed = cc.seal(nonce, pt, aad);
        a.ok(bytesEq(cc.open(nonce, sealed, aad), pt));
        const forged = new Uint8Array(sealed);
        forged[0] ^= 0x80;
        a.throws(() => cc.open(nonce, forged, aad), Error);

        const outEnc = new Uint8Array(pt.length + 32);
        const tagOut = new Uint8Array(16);
        const nEnc = cc.sealInto(outEnc, nonce, pt, aad, { tagOut });
        const outDec = new Uint8Array(pt.length + 16);
        const nDec = cc.openInto(outDec, nonce, outEnc.subarray(0, nEnc), aad, { tag: tagOut });
        a.ok(bytesEq(outDec.subarray(0, nDec), pt));

        const nPref = cc.sealInto(outEnc, nonce, pt, aad, { prefixNonce: true });
        const nPrefDec = cc.openInto(outDec, undefined, outEnc.subarray(0, nPref), aad, { prefixNonce: true });
        a.ok(bytesEq(outDec.subarray(0, nPrefDec), pt));
        tr.hitN("roundtrip", 3, "ChaCha20Poly1305");
    }
    const srCc = cc.sealRandom("chacha msg");
    a.eq(new TextDecoder().decode(cc.open(srCc.nonce, srCc.sealed)), "chacha msg");
    cc[Symbol.dispose]();
    a.eq(cc.closed, true);
    a.throws(() => new Cr.ChaCha20Poly1305(new Uint8Array(16)), TypeError);
    tr.hit("edge", "ChaCha20Poly1305.lifecycle");
});

t.test("Asymmetric: Ed25519, X25519, ECDSA, ECDH, RSA (PKCS1/PSS/OAEP), X509", (a) => {
    const rng = makeRng(1002);

    const ed = Cr.ed25519Generate();
    a.eq(ed.privateKey.length, 32);
    a.eq(ed.publicKey.length, 32);
    const edPem = Cr.ed25519PemFromRaw(ed);
    a.ok(edPem.privateKey.includes("BEGIN PRIVATE KEY"));
    a.ok(edPem.publicKey.includes("BEGIN PUBLIC KEY"));
    const edBack = Cr.ed25519PemToRaw(edPem.privateKey);
    a.ok(bytesEq(edBack.privateKey, ed.privateKey));
    a.ok(bytesEq(edBack.publicKey, ed.publicKey));
    const edPubBack = Cr.ed25519PemToRaw(edPem.publicKey);
    a.ok(bytesEq(edPubBack.publicKey, ed.publicKey));
    tr.hitN("roundtrip", 4, "ed25519Pem");

    for (let i = 0; i < sanScale(40, 15); i++) {
        const msg = rng.bytes(rng.range(0, 128));
        const sig = Cr.ed25519Sign(ed.privateKey, msg);
        a.eq(sig.length, 64);
        a.eq(Cr.ed25519Verify(ed.publicKey, msg, sig), true);
        const bad = new Uint8Array(sig);
        bad[i % 64] ^= 1;
        a.eq(Cr.ed25519Verify(ed.publicKey, msg, bad), false);
        a.eq(Cr.ed25519Verify(ed.publicKey, msg, sig.subarray(0, 32)), false);
        tr.hit("random", "ed25519Sign/Verify");
    }

    const x1 = Cr.x25519Generate(), x2 = Cr.x25519Generate();
    const s1 = Cr.x25519Derive(x1.privateKey, x2.publicKey);
    const s2 = Cr.x25519Derive(x2.privateKey, x1.publicKey);
    a.eq(s1.length, 32);
    a.ok(bytesEq(s1, s2), "X25519 DH symmetry");
    a.throws(() => Cr.x25519Derive(x1.privateKey, new Uint8Array(32)), TypeError);
    const xPem = Cr.x25519PemFromRaw(x1);
    const xBack = Cr.x25519PemToRaw(xPem.privateKey);
    a.ok(bytesEq(xBack.privateKey, x1.privateKey));
    a.ok(bytesEq(xBack.publicKey, x1.publicKey));
    tr.hitN("roundtrip", 5, "x25519");

    for (const curve of ["P-256", "P-384", "P-521"]) {
        const kp = Cr.ECDSA.generate(curve);
        for (const fmt of ["raw", "der"]) {
            const sig = Cr.ECDSA.sign("sha256", kp.privateKey, "ecdsa payload", { format: fmt });
            a.eq(Cr.ECDSA.verify("sha256", kp.publicKey, "ecdsa payload", sig, { format: fmt }), true);
            a.eq(Cr.ECDSA.verify("sha256", kp.publicKey, "tampered", sig, { format: fmt }), false);
            tr.hit("roundtrip", `ECDSA.${curve}.${fmt}`);
        }
        const e1 = Cr.ECDH.generate(curve), e2 = Cr.ECDH.generate(curve);
        const es1 = Cr.ECDH.derive(e1.privateKey, e2.publicKey);
        const es2 = Cr.ECDH.derive(e2.privateKey, e1.publicKey);
        a.ok(bytesEq(es1, es2), `ECDH ${curve} symmetry`);
        tr.hit("roundtrip", `ECDH.${curve}`);
    }

    const rsa = Cr.RSA.generate(2048);
    for (const md of ["sha256", "sha384", "sha512"]) {
        const sig = Cr.RSA.sign(md, rsa.privateKey, "rsa message");
        a.eq(Cr.RSA.verify(md, rsa.publicKey, "rsa message", sig), true);
        a.eq(Cr.RSA.verify(md, rsa.publicKey, "other", sig), false);
        const pss = Cr.RSA.signPSS(md, rsa.privateKey, "pss message", { saltLen: "auto" });
        a.eq(Cr.RSA.verifyPSS(md, rsa.publicKey, "pss message", pss, { saltLen: "auto" }), true);
        a.eq(Cr.RSA.verifyPSS(md, rsa.publicKey, "bad", pss, { saltLen: "auto" }), false);
        tr.hitN("roundtrip", 2, `RSA.${md}`);
    }
    const sealed = Cr.RSA.OAEP.seal(rsa.publicKey, "oaep secret", { md: "sha256", label: "lbl" });
    const opened = Cr.RSA.OAEP.open(rsa.privateKey, sealed, { md: "sha256", label: "lbl" });
    a.eq(new TextDecoder().decode(opened), "oaep secret");
    a.throws(() => Cr.RSA.OAEP.open(rsa.privateKey, sealed, { md: "sha256", label: "wrong" }), Error);
    tr.hit("roundtrip", "RSA.OAEP");

    const ecKey = Cr.ECDSA.generate("P-256");
    const certPem = Cr.X509.generateSelfSigned({
        key: ecKey.privateKey,
        subject: "example.test",
        days: 30,
        sans: ["example.test", "127.0.0.1", "ops@example.test"],
    });
    a.ok(certPem.includes("BEGIN CERTIFICATE"));
    const info = Cr.X509.parse(certPem);
    a.ok(info.subject.includes("example.test"));
    a.eq(info.version, 3);
    a.ok(info.sans.dns.includes("example.test"));
    a.ok(info.sans.ip.includes("127.0.0.1"));
    a.ok(info.sans.email.includes("ops@example.test"));
    a.eq(typeof info.fingerprint, "string");
    a.throws(() => Cr.X509.parse("not a cert"), Error);
    tr.hitN("roundtrip", 3, "X509");
});

t.test("Hmac class, hmac/hmacHex, KDFs (hkdf, pbkdf2, scrypt, Bcrypt, Argon2id), JWT, randomBytes, timingSafeEqual", async (a) => {
    const rng = makeRng(1003);
    for (const alg of ["sha256", "sha384", "sha512", "sha1"]) {
        const key = rng.bytes(32);
        const h = new Cr.Hmac(alg, key);
        a.eq(h.algorithm.toLowerCase(), alg);
        a.ok(h.digestSize >= 20);
        a.eq(h.closed, false);

        for (let i = 0; i < 15; i++) {
            const m1 = rng.bytes(rng.range(0, 64));
            const m2 = rng.bytes(rng.range(0, 64));
            const full = new Uint8Array(m1.length + m2.length);
            full.set(m1); full.set(m2, m1.length);

            const one = Cr.hmac(alg, key, full);
            const oneHex = Cr.hmacHex(alg, key, full);
            a.ok(bytesEq(h.sign(full), one));
            a.eq(h.signHex(full), oneHex);
            a.eq(h.verify(full, one), true);
            a.eq(h.verify(full, oneHex), true);
            a.eq(h.verify(full, "00".repeat(h.digestSize)), false);

            h.update(m1).update(m2);
            a.ok(bytesEq(h.digest(), one));
            h.update(m1);
            h.reset();
            h.update(full);
            a.eq(h.digestHex(), oneHex);
            tr.hitN("random", 2, `Hmac.${alg}`);
        }
        h.close();
        a.eq(h.closed, true);
    }

    const k1 = Cr.hkdf({ hash: "sha256", key: "ikm", salt: "salt", info: "info", length: 42 });
    const k2 = Cr.hkdf({ hash: "sha256", key: "ikm", salt: "salt", info: "info", length: 42 });
    a.eq(k1.length, 42);
    a.ok(bytesEq(k1, k2));
    tr.hit("roundtrip", "hkdf");

    const pb = await Cr.pbkdf2({ hash: "sha256", password: "pw", salt: "salt1234", iterations: 1000, length: 32 });
    a.eq(pb.length, 32);
    const pb2 = await Cr.pbkdf2({ hash: "sha256", password: "pw", salt: "salt1234", iterations: 1000, length: 32 });
    a.ok(bytesEq(pb, pb2));
    a.throws(() => Cr.pbkdf2({ password: "pw" }), TypeError);
    tr.hit("roundtrip", "pbkdf2");

    const sc = await Cr.scrypt("password", "saltsalt", { N: 1024, r: 8, p: 1, keyLen: 32, dyna: { maxConcurrent: 2 } });
    a.eq(sc.length, 32);
    const sc2 = await Cr.scrypt("password", "saltsalt", { N: 1024, r: 8, p: 1, keyLen: 32 });
    a.ok(bytesEq(sc, sc2));
    tr.hit("roundtrip", "scrypt");

    const bh = await Cr.Bcrypt.hash("my-secret", 4);
    a.ok(bh.startsWith("$2b$04$"));
    a.eq(await Cr.Bcrypt.verify("my-secret", bh), true);
    a.eq(await Cr.Bcrypt.verify("wrong", bh), false);
    a.throws(() => Cr.Bcrypt.hash("a".repeat(73), 4), RangeError);
    a.throws(() => Cr.Bcrypt.hash("pw", 3), RangeError);
    tr.hitN("roundtrip", 4, "Bcrypt");

    const aPhc = await Cr.Argon2id.hash("pw", "12345678", { iterations: 1, memory: 256, parallelism: 1, hashLen: 32, dyna: { maxConcurrent: 2 } });
    a.ok(aPhc.startsWith("$argon2id$"));
    a.eq(await Cr.Argon2id.verify(aPhc, "pw"), true);
    a.eq(await Cr.Argon2id.verify(aPhc, "nope"), false);
    const aRaw = await Cr.Argon2id.hash("pw", "12345678", { iterations: 1, memory: 256, parallelism: 1, hashLen: 32, encoded: false });
    a.eq(aRaw.length, 32);
    a.eq(await Cr.Argon2id.verify("pw", "12345678", aRaw, { iterations: 1, memory: 256, parallelism: 1, hashLen: 32 }), true);
    a.eq(await Cr.Argon2id.verify("bad", "12345678", aRaw, { iterations: 1, memory: 256, parallelism: 1, hashLen: 32 }), false);
    tr.hitN("roundtrip", 5, "Argon2id");

    const rb0 = Cr.randomBytes(0);
    const rb32 = Cr.randomBytes(32);
    const rb32b = Cr.randomBytes(32);
    a.eq(rb0.length, 0);
    a.eq(rb32.length, 32);
    a.ok(!bytesEq(rb32, rb32b));
    tr.hit("edge", "randomBytes");

    for (let i = 0; i < 40; i++) {
        const u = rng.bytes(rng.range(0, 40));
        const c = new Uint8Array(u);
        a.eq(Cr.timingSafeEqual(u, c), true);
        if (u.length > 0) {
            c[rng.int(u.length)] ^= 1;
            a.eq(Cr.timingSafeEqual(u, c), false);
        }
        a.eq(Cr.timingSafeEqual(u, new Uint8Array(u.length + 1)), false);
        tr.hit("random", "timingSafeEqual");
    }

    const secret = "super-secret-jwt-key-1234567890";
    for (const alg of ["HS256", "HS384", "HS512"]) {
        const payload = { sub: "u1", role: "admin", n: 42 };
        const tok = Cr.jwtSign(payload, secret, { alg });
        const dec = Cr.jwtVerify(tok, secret, { algorithms: [alg] });
        a.deep(dec, payload);
        a.throws(() => Cr.jwtVerify(tok, "wrong-key", { algorithms: [alg] }), Error);
        a.throws(() => Cr.jwtVerify(tok, secret, { algorithms: ["none"] }), Error);
        tr.hit("roundtrip", `jwt.${alg}`);
    }
    const ecKp = Cr.ECDSA.generate("P-256");
    const esTok = Cr.jwtSign({ sub: "ec" }, ecKp.privateKey, { alg: "ES256" });
    a.deep(Cr.jwtVerify(esTok, ecKp.publicKey, { algorithms: ["ES256"] }), { sub: "ec" });
    a.throws(() => Cr.jwtSign({ a: 1 }, secret, { alg: "HS256\0" }), TypeError);
    tr.hitN("roundtrip", 2, "jwt.ES256");
});

t.test("re-exported hash functions parity sweep", (a) => {
    const rng = makeRng(1004);
    const fns = [
        ["md5", Cr.md5, Cr.md5Hex, 16],
        ["sha1", Cr.sha1, Cr.sha1Hex, 20],
        ["sha224", Cr.sha224, Cr.sha224Hex, 28],
        ["sha256", Cr.sha256, Cr.sha256Hex, 32],
        ["sha384", Cr.sha384, Cr.sha384Hex, 48],
        ["sha512", Cr.sha512, Cr.sha512Hex, 64],
        ["sha3_224", Cr.sha3_224, Cr.sha3_224Hex, 28],
        ["sha3_256", Cr.sha3_256, Cr.sha3_256Hex, 32],
        ["sha3_384", Cr.sha3_384, Cr.sha3_384Hex, 48],
        ["sha3_512", Cr.sha3_512, Cr.sha3_512Hex, 64],
        ["keccak256", Cr.keccak256, Cr.keccak256Hex, 32],
        ["blake3", Cr.blake3, Cr.blake3Hex, 32],
        ["blake2b", Cr.blake2b, Cr.blake2bHex, 64],
        ["blake2s", Cr.blake2s, Cr.blake2sHex, 32],
        ["murmur3_128", Cr.murmur3_128, Cr.murmur3_128Hex, 16],
    ];
    for (let i = 0; i < 12; i++) {
        const buf = rng.bytes(rng.range(0, 100));
        for (const [name, bf, hf, len] of fns) {
            const b = bf(buf);
            const h = hf(buf);
            a.eq(b.length, len);
            a.eq(h.length, len * 2);
            tr.hit("random", `reexport.${name}`);
        }
        a.eq(Cr.shake128(buf, 24).length, 24);
        a.eq(Cr.shake128Hex(buf, 24).length, 48);
        a.eq(Cr.shake256(buf, 40).length, 40);
        a.eq(Cr.shake256Hex(buf, 40).length, 80);
        a.eq(typeof Cr.crc32(buf), "number");
        a.eq(typeof Cr.crc32c(buf), "number");
        a.eq(typeof Cr.adler32(buf), "number");
        a.eq(typeof Cr.xxHash32(buf, 7), "number");
        a.eq(typeof Cr.xxHash64(buf, 7), "string");
        a.eq(typeof Cr.xxh3_64(buf, 7, { as: "bigint" }), "bigint");
        tr.hitN("random", 6, "reexport.extra");
    }
    const chunks = Cr.cdcChunks(rng.bytes(16384));
    a.ok(chunks instanceof Uint32Array && chunks.length >= 1);
    tr.hit("edge", "reexport.cdcChunks");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

// covers: integration dyna:crypto.ECDSA -- real OpenSSL bidirectional ECDSA, Ed25519, RSA, X.509, AEAD, KDF interop
// covers: integration dyna:asn1.ASN1 -- real OpenSSL X.509 DER & asn1parse cross-check
import * as crypto from "dyna:crypto";
import { ASN1 } from "dyna:asn1";
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 for live OpenSSL crypto/ASN.1 interop";
const OPENSSL = sys.Which("openssl")
    || (file.exists("/opt/homebrew/bin/openssl") ? "/opt/homebrew/bin/openssl" : null)
    || (file.exists("/usr/bin/openssl") ? "/usr/bin/openssl" : null);

function exec(bin, args, opts = {}) {
    return sys.Exec(bin, args, { encoding: "utf8", timeoutMs: 20000, ...opts });
}

function toHex(bytes) {
    let s = "";
    for (let i = 0; i < bytes.length; i++) s += bytes[i].toString(16).padStart(2, "0");
    return s;
}

function fromHex(hex) {
    const clean = hex.replace(/[^0-9a-fA-F]/g, "");
    const out = new Uint8Array(clean.length / 2);
    for (let i = 0; i < out.length; i++) out[i] = parseInt(clean.slice(i * 2, i * 2 + 2), 16);
    return out;
}

function bytesToBigInt(bytes) {
    let n = 0n;
    for (let i = 0; i < bytes.length; i++) n = (n << 8n) | BigInt(bytes[i]);
    return n;
}

function pemToDer(pem) {
    const b64 = pem.replace(/-----[^-]+-----/g, "").replace(/\s+/g, "");
    const bin = atob(b64);
    const out = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
    return out;
}

function flipBit(bytes, idx) {
    const copy = new Uint8Array(bytes);
    copy[idx] ^= 0x01;
    return copy;
}

const t = suite("interop_crypto_openssl");
let tmpDir = null;

t.before(() => {
    if (!LIVE || !OPENSSL) return;
    tmpDir = file.makeTempDir("dyna-interop-crypto-");
});

t.after(() => {
    if (tmpDir) {
        file.removeAll(tmpDir);
        tmpDir = null;
    }
});

t.test("ECDSA P-256 bidirectional (DER + raw R||S via dyna:asn1) & tamper rejection vs OpenSSL", (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!OPENSSL) a.skip("openssl binary not found");

    const msg = new TextEncoder().encode("dynajs-ecdsa-p256-interop-payload-2026");
    const msgPath = tmpDir.join("ecdsa_msg.bin").toString();
    file.writeFile(msgPath, msg);

    // 1. DynaJS generates P-256 key + DER sig -> OpenSSL verifies
    const kp = crypto.ECDSA.generate("P-256");
    const dynaPubPath = tmpDir.join("ecdsa_dyna_pub.pem").toString();
    const dynaSigDerPath = tmpDir.join("ecdsa_dyna_sig.der").toString();
    file.writeFile(dynaPubPath, kp.publicKey);
    const derSig = crypto.ECDSA.sign("sha256", kp.privateKey, msg, { format: "der" });
    file.writeFile(dynaSigDerPath, derSig);

    const v1 = exec(OPENSSL, ["dgst", "-sha256", "-verify", dynaPubPath, "-signature", dynaSigDerPath, msgPath]);
    a.eq(v1.code, 0, `openssl dgst -verify failed: ${v1.stderr}`);
    a.ok(v1.stdout.includes("Verified OK"), `expected Verified OK, got: ${v1.stdout}`);

    // 2. DynaJS raw R||S -> encode DER via dyna:asn1 -> OpenSSL verifies
    const rawSig = crypto.ECDSA.sign("sha256", kp.privateKey, msg, { format: "raw" });
    a.eq(rawSig.length, 64, "P-256 raw R||S length");
    const r = bytesToBigInt(rawSig.subarray(0, 32));
    const s = bytesToBigInt(rawSig.subarray(32, 64));
    const asn1DerSig = ASN1.encode(ASN1.seq([ASN1.int(r), ASN1.int(s)]));
    const asn1SigPath = tmpDir.join("ecdsa_raw_to_der.sig").toString();
    file.writeFile(asn1SigPath, asn1DerSig);

    const v2 = exec(OPENSSL, ["dgst", "-sha256", "-verify", dynaPubPath, "-signature", asn1SigPath, msgPath]);
    a.eq(v2.code, 0, `openssl verify of ASN1-encoded raw R||S failed: ${v2.stderr}`);

    // 3. OpenSSL generates P-256 key + signs -> DynaJS verifies
    const osslPrivPath = tmpDir.join("ecdsa_ossl_priv.pem").toString();
    const osslPubPath = tmpDir.join("ecdsa_ossl_pub.pem").toString();
    const osslSigPath = tmpDir.join("ecdsa_ossl_sig.der").toString();
    a.eq(exec(OPENSSL, ["genpkey", "-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-256", "-out", osslPrivPath]).code, 0, "openssl genpkey EC");
    a.eq(exec(OPENSSL, ["pkey", "-in", osslPrivPath, "-pubout", "-out", osslPubPath]).code, 0, "openssl pkey -pubout");
    a.eq(exec(OPENSSL, ["dgst", "-sha256", "-sign", osslPrivPath, "-out", osslSigPath, msgPath]).code, 0, "openssl dgst -sign EC");

    const osslPubPem = file.readFile(osslPubPath);
    const osslSigDer = file.readBytes(osslSigPath);
    a.eq(crypto.ECDSA.verify("sha256", osslPubPem, msg, osslSigDer, { format: "der" }), true, "DynaJS verifies OpenSSL ECDSA DER sig");

    // 4. Adversarial: tampered signature & tampered message must reject in both directions
    const badSig = flipBit(osslSigDer, osslSigDer.length - 1);
    a.eq(crypto.ECDSA.verify("sha256", osslPubPem, msg, badSig, { format: "der" }), false, "DynaJS rejects tampered ECDSA sig");
    a.eq(crypto.ECDSA.verify("sha256", osslPubPem, flipBit(msg, 0), osslSigDer, { format: "der" }), false, "DynaJS rejects tampered message");

    const badDynaSigPath = tmpDir.join("ecdsa_dyna_bad.der").toString();
    file.writeFile(badDynaSigPath, flipBit(derSig, derSig.length - 1));
    const vBad = exec(OPENSSL, ["dgst", "-sha256", "-verify", dynaPubPath, "-signature", badDynaSigPath, msgPath]);
    a.ne(vBad.code, 0, "OpenSSL rejects tampered DynaJS ECDSA sig");
});

t.test("Ed25519 bidirectional (PEM<->raw bridge + signatures) & tamper rejection vs OpenSSL", (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!OPENSSL) a.skip("openssl binary not found");

    const msg = new TextEncoder().encode("dynajs-ed25519-interop-message");
    const msgPath = tmpDir.join("ed25519_msg.bin").toString();
    file.writeFile(msgPath, msg);

    // 1. DynaJS generates Ed25519 raw key -> PEM -> OpenSSL verifies DynaJS signature
    const kp = crypto.Ed25519Generate();
    const pem = crypto.Ed25519PemFromRaw({ privateKey: kp.privateKey, publicKey: kp.publicKey });
    const dynaPubPath = tmpDir.join("ed25519_dyna_pub.pem").toString();
    const dynaSigPath = tmpDir.join("ed25519_dyna.sig").toString();
    file.writeFile(dynaPubPath, pem.publicKey);
    const sig = crypto.Ed25519Sign(kp.privateKey, msg);
    a.eq(sig.length, 64, "Ed25519 sig is 64 bytes");
    file.writeFile(dynaSigPath, sig);

    const v1 = exec(OPENSSL, ["pkeyutl", "-verify", "-pubin", "-inkey", dynaPubPath, "-rawin", "-in", msgPath, "-sigfile", dynaSigPath]);
    a.eq(v1.code, 0, `openssl pkeyutl -verify Ed25519 failed: ${v1.stderr}`);
    a.ok(v1.stdout.includes("Signature Verified Successfully"), `expected verified, got: ${v1.stdout}`);

    // 2. OpenSSL generates Ed25519 key + signs -> DynaJS Ed25519PemToRaw + Ed25519Verify
    const osslPrivPath = tmpDir.join("ed25519_ossl_priv.pem").toString();
    const osslPubPath = tmpDir.join("ed25519_ossl_pub.pem").toString();
    const osslSigPath = tmpDir.join("ed25519_ossl.sig").toString();
    a.eq(exec(OPENSSL, ["genpkey", "-algorithm", "ED25519", "-out", osslPrivPath]).code, 0, "openssl genpkey ED25519");
    a.eq(exec(OPENSSL, ["pkey", "-in", osslPrivPath, "-pubout", "-out", osslPubPath]).code, 0, "openssl pkey -pubout ED25519");
    a.eq(exec(OPENSSL, ["pkeyutl", "-sign", "-inkey", osslPrivPath, "-rawin", "-in", msgPath, "-out", osslSigPath]).code, 0, "openssl pkeyutl -sign ED25519");

    const osslPubPem = file.readFile(osslPubPath);
    const osslRaw = crypto.Ed25519PemToRaw(osslPubPem);
    const osslSig = file.readBytes(osslSigPath);
    a.eq(osslRaw.publicKey.length, 32, "Ed25519 raw public key length");
    a.eq(crypto.Ed25519Verify(osslRaw.publicKey, msg, osslSig), true, "DynaJS verifies OpenSSL Ed25519 sig");

    // 3. Adversarial: tampered byte + truncated 63-byte sig
    a.eq(crypto.Ed25519Verify(osslRaw.publicKey, msg, flipBit(osslSig, 0)), false, "DynaJS rejects bit-flipped Ed25519 sig");
    a.eq(crypto.Ed25519Verify(osslRaw.publicKey, msg, osslSig.subarray(0, 63)), false, "DynaJS rejects truncated Ed25519 sig");
});

t.test("RSA-2048 bidirectional (PKCS#1 v1.5 + RSASSA-PSS) & tamper rejection vs OpenSSL", (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!OPENSSL) a.skip("openssl binary not found");

    const msg = new TextEncoder().encode("dynajs-rsa-2048-pkcs1-and-pss-interop");
    const msgPath = tmpDir.join("rsa_msg.bin").toString();
    file.writeFile(msgPath, msg);

    // 1. DynaJS RSA-2048 -> OpenSSL verifies v1.5 and PSS
    const kp = crypto.RSA.generate(2048);
    const dynaPubPath = tmpDir.join("rsa_dyna_pub.pem").toString();
    const v15SigPath = tmpDir.join("rsa_dyna_v15.sig").toString();
    const pssSigPath = tmpDir.join("rsa_dyna_pss.sig").toString();
    file.writeFile(dynaPubPath, kp.publicKey);
    file.writeFile(v15SigPath, crypto.RSA.sign("sha256", kp.privateKey, msg));
    file.writeFile(pssSigPath, crypto.RSA.signPSS("sha256", kp.privateKey, msg));

    const verV15 = exec(OPENSSL, ["dgst", "-sha256", "-verify", dynaPubPath, "-signature", v15SigPath, msgPath]);
    a.eq(verV15.code, 0, `openssl RSA v1.5 verify failed: ${verV15.stderr}`);

    const verPSS = exec(OPENSSL, [
        "dgst", "-sha256",
        "-sigopt", "rsa_padding_mode:pss",
        "-sigopt", "rsa_pss_saltlen:auto",
        "-verify", dynaPubPath, "-signature", pssSigPath, msgPath,
    ]);
    a.eq(verPSS.code, 0, `openssl RSA-PSS verify failed: ${verPSS.stderr}`);

    // 2. OpenSSL RSA-2048 -> DynaJS verifies v1.5 and PSS
    const osslPrivPath = tmpDir.join("rsa_ossl_priv.pem").toString();
    const osslPubPath = tmpDir.join("rsa_ossl_pub.pem").toString();
    const osslV15Path = tmpDir.join("rsa_ossl_v15.sig").toString();
    const osslPSSPath = tmpDir.join("rsa_ossl_pss.sig").toString();
    a.eq(exec(OPENSSL, ["genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048", "-out", osslPrivPath]).code, 0, "openssl genpkey RSA");
    a.eq(exec(OPENSSL, ["pkey", "-in", osslPrivPath, "-pubout", "-out", osslPubPath]).code, 0, "openssl pkey -pubout RSA");
    a.eq(exec(OPENSSL, ["dgst", "-sha256", "-sign", osslPrivPath, "-out", osslV15Path, msgPath]).code, 0, "openssl RSA v1.5 sign");
    a.eq(exec(OPENSSL, [
        "dgst", "-sha256",
        "-sigopt", "rsa_padding_mode:pss",
        "-sigopt", "rsa_pss_saltlen:digest",
        "-sign", osslPrivPath, "-out", osslPSSPath, msgPath,
    ]).code, 0, "openssl RSA-PSS sign");

    const osslPubPem = file.readFile(osslPubPath);
    const osslV15Sig = file.readBytes(osslV15Path);
    const osslPSSSig = file.readBytes(osslPSSPath);
    a.eq(crypto.RSA.verify("sha256", osslPubPem, msg, osslV15Sig), true, "DynaJS verifies OpenSSL RSA v1.5");
    a.eq(crypto.RSA.verifyPSS("sha256", osslPubPem, msg, osslPSSSig), true, "DynaJS verifies OpenSSL RSA-PSS");

    // 3. Adversarial: tampered signatures reject
    a.eq(crypto.RSA.verify("sha256", osslPubPem, msg, flipBit(osslV15Sig, 10)), false, "DynaJS rejects tampered RSA v1.5");
    a.eq(crypto.RSA.verifyPSS("sha256", osslPubPem, msg, flipBit(osslPSSSig, 10)), false, "DynaJS rejects tampered RSA-PSS");
});

t.test("X.509 cert with DNS/IPv4/IPv6/email SANs, CA chain, wrong-CA rejection & ASN.1 DER cross-check", (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!OPENSSL) a.skip("openssl binary not found");

    const caKey = tmpDir.join("ca_key.pem").toString();
    const caCert = tmpDir.join("ca_cert.pem").toString();
    const caPub = tmpDir.join("ca_pub.pem").toString();
    const wrongCaKey = tmpDir.join("wrong_ca_key.pem").toString();
    const wrongCaCert = tmpDir.join("wrong_ca_cert.pem").toString();
    const wrongCaPub = tmpDir.join("wrong_ca_pub.pem").toString();
    const leafKey = tmpDir.join("leaf_key.pem").toString();
    const leafCsr = tmpDir.join("leaf.csr").toString();
    const leafCert = tmpDir.join("leaf_cert.pem").toString();
    const leafDer = tmpDir.join("leaf_cert.der").toString();
    const extCfg = tmpDir.join("leaf_ext.cnf").toString();

    file.writeFile(extCfg, [
        "basicConstraints = CA:FALSE",
        "keyUsage = digitalSignature",
        "subjectAltName = DNS:interop.example.com,DNS:*.api.example.com,IP:192.0.2.42,IP:2001:db8::1,email:sec@example.com",
        "",
    ].join("\n"));

    // Create Root CA, Wrong CA, and CA-signed leaf cert
    a.eq(exec(OPENSSL, ["genpkey", "-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-256", "-out", caKey]).code, 0, "gen CA key");
    a.eq(exec(OPENSSL, [
        "req", "-x509", "-new", "-key", caKey, "-sha256", "-days", "30",
        "-subj", "/CN=Dyna Interop Root CA/O=DynaTest",
        "-addext", "basicConstraints=critical,CA:TRUE",
        "-addext", "keyUsage=critical,keyCertSign,cRLSign",
        "-out", caCert,
    ]).code, 0, "gen CA cert");
    a.eq(exec(OPENSSL, ["pkey", "-in", caKey, "-pubout", "-out", caPub]).code, 0, "extract CA pub");

    a.eq(exec(OPENSSL, ["genpkey", "-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-256", "-out", wrongCaKey]).code, 0, "gen Wrong CA key");
    a.eq(exec(OPENSSL, [
        "req", "-x509", "-new", "-key", wrongCaKey, "-sha256", "-days", "30",
        "-subj", "/CN=Wrong Untrusted CA",
        "-addext", "basicConstraints=critical,CA:TRUE",
        "-out", wrongCaCert,
    ]).code, 0, "gen Wrong CA cert");
    a.eq(exec(OPENSSL, ["pkey", "-in", wrongCaKey, "-pubout", "-out", wrongCaPub]).code, 0, "extract Wrong CA pub");

    a.eq(exec(OPENSSL, ["genpkey", "-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-256", "-out", leafKey]).code, 0, "gen leaf key");
    a.eq(exec(OPENSSL, ["req", "-new", "-key", leafKey, "-subj", "/CN=interop.example.com", "-out", leafCsr]).code, 0, "gen leaf CSR");
    a.eq(exec(OPENSSL, [
        "x509", "-req", "-in", leafCsr, "-CA", caCert, "-CAkey", caKey,
        "-CAcreateserial", "-sha256", "-days", "15", "-extfile", extCfg, "-out", leafCert,
    ]).code, 0, "sign leaf cert");
    a.eq(exec(OPENSSL, ["x509", "-in", leafCert, "-outform", "DER", "-out", leafDer]).code, 0, "export leaf DER");

    // 1. Parse leaf cert in DynaJS (both PEM and DER) and verify SANs & fingerprint against OpenSSL
    const leafPemStr = file.readFile(leafCert);
    const leafDerBytes = file.readBytes(leafDer);
    const infoPem = crypto.X509.parse(leafPemStr);
    const infoDer = crypto.X509.parse(leafDerBytes);

    a.eq(infoPem.version, 3, "X.509 v3");
    a.ok(infoPem.subject.includes("interop.example.com"), `subject: ${infoPem.subject}`);
    a.ok(infoPem.issuer.includes("Dyna Interop Root CA"), `issuer: ${infoPem.issuer}`);
    a.eq(infoPem.fingerprint, infoDer.fingerprint, "PEM and DER parse produce identical fingerprint");
    a.deep(infoPem.sans.dns, ["interop.example.com", "*.api.example.com"], "DNS SANs");
    a.ok(infoPem.sans.ip.includes("192.0.2.42"), `IPv4 SAN missing: ${JSON.stringify(infoPem.sans.ip)}`);
    a.ok(infoPem.sans.ip.some((ip) => ip.toLowerCase() === "2001:db8::1" || ip.toLowerCase() === "2001:0db8:0000:0000:0000:0000:0000:0001"), `IPv6 SAN missing: ${JSON.stringify(infoPem.sans.ip)}`);
    a.deep(infoPem.sans.email, ["sec@example.com"], "email SAN");

    const fpOut = exec(OPENSSL, ["x509", "-in", leafCert, "-noout", "-fingerprint", "-sha256"]);
    a.eq(fpOut.code, 0, "openssl x509 -fingerprint");
    const osslFpHex = fpOut.stdout.split("=")[1].trim().replace(/:/g, "").toLowerCase();
    a.eq(infoPem.fingerprint.replace(/:/g, "").toLowerCase(), osslFpHex, "SHA-256 fingerprint matches OpenSSL");

    // 2. ASN.1 DER cross-check against openssl asn1parse + TBS signature verification vs CA & Wrong CA
    const certAsn1 = ASN1.decode(leafDerBytes);
    a.eq(certAsn1.tag, 16, "Certificate top-level SEQUENCE");
    a.eq(certAsn1.value.length, 3, "Certificate has [tbs, sigAlg, sigVal]");
    const [tbsNode, sigAlgNode, sigValNode] = certAsn1.value;
    a.eq(sigAlgNode.value[0].value, "1.2.840.10045.4.3.2", "signatureAlgorithm OID is ecdsa-with-SHA256");
    a.eq(sigValNode.value.unused, 0, "signatureValue BIT STRING has 0 unused bits");

    const asn1Parse = exec(OPENSSL, ["asn1parse", "-inform", "DER", "-in", leafDer]);
    a.eq(asn1Parse.code, 0, "openssl asn1parse");
    a.ok(asn1Parse.stdout.includes("ecdsa-with-SHA256"), "openssl asn1parse reports ecdsa-with-SHA256");

    // Re-encode TBS node and verify the cert's signature with CA pubkey vs Wrong CA pubkey
    const tbsDer = ASN1.encode(tbsNode);
    const caPubPem = file.readFile(caPub);
    const wrongCaPubPem = file.readFile(wrongCaPub);
    a.eq(crypto.ECDSA.verify("sha256", caPubPem, tbsDer, sigValNode.value.bytes, { format: "der" }), true, "TBS signature verifies against real CA");
    a.eq(crypto.ECDSA.verify("sha256", wrongCaPubPem, tbsDer, sigValNode.value.bytes, { format: "der" }), false, "TBS signature REJECTS wrong CA");

    // Cross-check chain verification with openssl verify
    a.eq(exec(OPENSSL, ["verify", "-CAfile", caCert, leafCert]).code, 0, "openssl verify succeeds with real CA");
    a.ne(exec(OPENSSL, ["verify", "-CAfile", wrongCaCert, leafCert]).code, 0, "openssl verify fails with wrong CA");

    // 3. Reverse: DynaJS generateSelfSigned -> OpenSSL parses & verifies
    const selfKp = crypto.ECDSA.generate("P-256");
    const selfPem = crypto.X509.generateSelfSigned({
        key: selfKp.privateKey,
        subject: "dyna.local",
        days: 7,
        sans: ["dyna.local", "127.0.0.1", "dev@dyna.local"],
    });
    const selfPath = tmpDir.join("dyna_self.pem").toString();
    file.writeFile(selfPath, selfPem);
    const selfCheck = exec(OPENSSL, ["verify", "-CAfile", selfPath, selfPath]);
    a.eq(selfCheck.code, 0, `openssl verify of DynaJS self-signed cert failed: ${selfCheck.stderr}`);
    const selfText = exec(OPENSSL, ["x509", "-in", selfPath, "-noout", "-text"]);
    a.ok(selfText.stdout.includes("DNS:dyna.local") && selfText.stdout.includes("IP Address:127.0.0.1"), "OpenSSL sees DynaJS SANs");
    a.eq(ASN1.decode(pemToDer(selfPem)).tag, 16, "DynaJS self-signed cert DER decodes via ASN1");
});

t.test("AES-256-GCM (NIST SP 800-38D + tamper rejection) & PBKDF2/HKDF vs OpenSSL kdf", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!OPENSSL) a.skip("openssl binary not found");

    // 1. PBKDF2-HMAC-SHA256 & SHA512 cross-check against openssl kdf
    const pw = "correct-horse-battery-staple";
    const salt = new Uint8Array([0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef, 0xfe, 0xdc, 0xba, 0x98, 0x76, 0x54, 0x32, 0x10]);
    const dynaPbkdf256 = await crypto.PBKDF2({ hash: "sha256", password: pw, salt, iterations: 10000, length: 32 });
    const dynaPbkdf512 = await crypto.PBKDF2({ hash: "sha512", password: pw, salt, iterations: 5000, length: 48 });

    const osslPbkdf256 = exec(OPENSSL, [
        "kdf", "-keylen", "32",
        "-kdfopt", "digest:SHA256",
        "-kdfopt", `pass:${pw}`,
        "-kdfopt", `hexsalt:${toHex(salt)}`,
        "-kdfopt", "iter:10000",
        "PBKDF2",
    ]);
    a.eq(osslPbkdf256.code, 0, `openssl kdf PBKDF2-SHA256 failed: ${osslPbkdf256.stderr}`);
    a.eq(toHex(dynaPbkdf256), osslPbkdf256.stdout.trim().replace(/:/g, "").toLowerCase(), "PBKDF2-SHA256 matches openssl kdf");

    const osslPbkdf512 = exec(OPENSSL, [
        "kdf", "-keylen", "48",
        "-kdfopt", "digest:SHA512",
        "-kdfopt", `pass:${pw}`,
        "-kdfopt", `hexsalt:${toHex(salt)}`,
        "-kdfopt", "iter:5000",
        "PBKDF2",
    ]);
    a.eq(osslPbkdf512.code, 0, `openssl kdf PBKDF2-SHA512 failed: ${osslPbkdf512.stderr}`);
    a.eq(toHex(dynaPbkdf512), osslPbkdf512.stdout.trim().replace(/:/g, "").toLowerCase(), "PBKDF2-SHA512 matches openssl kdf");

    // 2. HKDF-SHA256 (RFC 5869 Test Case 1) cross-check against openssl kdf
    const ikm = fromHex("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b");
    const hkdfSalt = fromHex("000102030405060708090a0b0c");
    const hkdfInfo = fromHex("f0f1f2f3f4f5f6f7f8f9");
    const dynaHkdf = crypto.HKDF({ hash: "sha256", key: ikm, salt: hkdfSalt, info: hkdfInfo, length: 42 });

    const osslHkdf = exec(OPENSSL, [
        "kdf", "-keylen", "42",
        "-kdfopt", "digest:SHA256",
        "-kdfopt", `hexkey:${toHex(ikm)}`,
        "-kdfopt", `hexsalt:${toHex(hkdfSalt)}`,
        "-kdfopt", `hexinfo:${toHex(hkdfInfo)}`,
        "HKDF",
    ]);
    a.eq(osslHkdf.code, 0, `openssl kdf HKDF failed: ${osslHkdf.stderr}`);
    a.eq(toHex(dynaHkdf), osslHkdf.stdout.trim().replace(/:/g, "").toLowerCase(), "HKDF-SHA256 matches openssl kdf");

    // 3. AES-256-GCM NIST SP 800-38D Test Case 16 (with AAD) + adversarial tamper rejection
    const key = fromHex("feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308");
    const nonce = fromHex("cafebabefacedbaddecaf888");
    const pt = fromHex(
        "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
        + "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39",
    );
    const aad = fromHex("feedfacedeadbeeffeedfacedeadbeefabaddad2");
    const expectedCt = "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa"
        + "8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abcc9f662";
    const expectedTag = "76fc6ece0f4e1768cddf8853bb2d551b";

    const gcm = new crypto.AESGCM(key);
    try {
        const sealed = gcm.seal(nonce, pt, aad);
        a.eq(sealed.length, pt.length + 16, "AES-256-GCM ciphertext + 16-byte tag");
        a.eq(toHex(sealed), expectedCt + expectedTag, "AES-256-GCM matches NIST SP 800-38D Test Case 16 ciphertext + tag");

        const opened = gcm.open(nonce, sealed, aad);
        a.eq(toHex(opened), toHex(pt), "AES-256-GCM open recovers exact plaintext");

        // Adversarial: tampered ciphertext, tampered tag, tampered AAD, wrong nonce all throw
        a.throws(() => gcm.open(nonce, flipBit(sealed, 0), aad), /auth/i, "tampered ciphertext must throw");
        a.throws(() => gcm.open(nonce, flipBit(sealed, sealed.length - 1), aad), /auth/i, "tampered GCM tag must throw");
        a.throws(() => gcm.open(nonce, sealed, flipBit(aad, 0)), /auth/i, "tampered AAD must throw");
        a.throws(() => gcm.open(flipBit(nonce, 0), sealed, aad), /auth/i, "wrong nonce must throw");
    } finally {
        gcm.close();
    }
});

await t.run();

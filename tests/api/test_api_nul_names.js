// covers: contract dyna:crypto.* dyna:compress.* dyna:otp.* dyna:validate.* dyna:decimal.* dyna:ml.* dyna:oauth2.* dyna:scrape.* dyna:webrtc.* dyna:hash.*
// An algorithm, format or host name holding a NUL byte is refused, never read as the prefix before the NUL.
import * as crypto from "dyna:crypto";
import * as compress from "dyna:compress";
import * as otp from "dyna:otp";
import * as validate from "dyna:validate";
import * as decimal from "dyna:decimal";
import * as ml from "dyna:ml";
import * as oauth2 from "dyna:oauth2";
import * as scrape from "dyna:scrape";
import * as webrtc from "dyna:webrtc";
import * as matcher from "dyna:matcher";
import * as hash from "dyna:hash";
import * as ai from "dyna:llm";
import * as df from "dyna:dataframe";
import * as html from "dyna:html";
import * as log from "dyna:log";
import { suite } from "../lib/kit.js";

const t = suite("test_api_nul_names");
const b64 = (s) => btoa(s).replace(/=+$/, "").replace(/\+/g, "-").replace(/\//g, "_");
const jwt = b64('{"alg":"HS256\\u0000x"}') + "." + b64("{}") + ".AAAA";
const KEY = "k".repeat(32);
const NUL = /must not contain a NUL byte/;
const rsa = crypto.RSA.generate(2048);
const ec = crypto.ECDSA.generate("P-256");
const col = (v) => new df.DataFrame({ s: [v], n: new Float64Array([1]) });
const cases = [
    ["RSA.sign md", NUL, () => crypto.RSA.sign("sha256\0x", rsa.privateKey, "m")],
    ["RSA.verify md", NUL, () => crypto.RSA.verify("sha256\0x", rsa.publicKey, "m", new Uint8Array(256))],
    ["RSA.signPSS md", NUL, () => crypto.RSA.signPSS("sha256\0x", rsa.privateKey, "m")],
    ["RSA.verifyPSS md", NUL, () => crypto.RSA.verifyPSS("sha256\0x", rsa.publicKey, "m", new Uint8Array(256))],
    ["RSA.signPSS mgf1Hash", NUL, () => crypto.RSA.signPSS("sha256", rsa.privateKey, "m", { mgf1Hash: "sha256\0x" })],
    ["OAEP md", NUL, () => crypto.RSA.OAEP.seal(rsa.publicKey, "m", { md: "sha256\0x" })],
    ["OAEP mgf1Hash", NUL, () => crypto.RSA.OAEP.seal(rsa.publicKey, "m", { mgf1Hash: "sha256\0x" })],
    ["ECDSA.sign md", NUL, () => crypto.ECDSA.sign("sha256\0x", ec.privateKey, "m")],
    ["ECDSA.verify md", NUL, () => crypto.ECDSA.verify("sha256\0x", ec.publicKey, "m", new Uint8Array(64))],
    ["ECDSA.generate curve", NUL, () => crypto.ECDSA.generate("P-256\0x")],
    ["X509 subject", NUL, () => crypto.X509.generateSelfSigned({ key: ec.privateKey, subject: "a\0x" })],
    ["X509 extension value", NUL, () => crypto.X509.generateSelfSigned({ key: ec.privateKey, extensions: [{ name: "keyUsage", value: "digitalSignature\0x" }] })],
    ["debug namespace", NUL, () => log.debug("app\0x")],
    ["Logger dest", NUL, () => new log.Logger({ dest: "tests/lib/kit.js\0x" })],
    ["rollover size", NUL, () => new log.Logger({ dest: "unused.log", rollover: { size: "10m\0x" } })],
    ["Anthropic apiKey", NUL, () => new ai.Anthropic({ apiKey: "k\0x" })],
    ["Anthropic baseURL", NUL, () => new ai.Anthropic({ apiKey: "k", baseURL: "https://a.example\0.evil.test" })],
    ["APIError type", NUL, () => new ai.APIError("m", { type: "overloaded_error\0x" })],
    ["APIError requestId", NUL, () => new ai.APIError("m", { requestId: "r\0x" })],
    ["APIError message", NUL, () => new ai.APIError("m\0x")],
    ["DataFrame string cell", NUL, () => col("a\0x")],
    ["DataFrame dictionary value", NUL, () => new df.DataFrame({ s: { codes: new Int32Array([0]), values: ["a\0x"] } })],
    ["DataFrame ISIN value", NUL, () => col("a").ISIN("s", ["a\0x"])],
    ["DataFrame GROUP_CONCAT sep", NUL, () => col("a").GROUP_CONCAT("s", ",\0x")],
    ["DataFrame RESAMPLE agg", NUL, () => col("a").RESAMPLE("n", 1, "sum\0x")],
    ["Money currency", NUL, () => new decimal.Money(1, "USD\0x")],
    ["Sanitizer tag", NUL, () => new html.Sanitizer({ allow: { ["a\0x"]: ["href"] } })],
    ["Sanitizer attribute", NUL, () => new html.Sanitizer({ allow: { a: ["href\0x"] } })],
    ["Sanitizer protocol key", NUL, () => new html.Sanitizer({ allow: { a: ["href"] }, protocols: { ["a.href\0x"]: ["https"] } })],
    ["Sanitizer protocol", NUL, () => new html.Sanitizer({ allow: { a: ["href"] }, protocols: { "a.href": ["javascript\0x"] } })],
    ["hkdf hash", NUL, () => crypto.hkdf({ hash: "sha256\0x", key: "k" })],
    ["pbkdf2 hash", NUL, () => crypto.pbkdf2({ hash: "sha256\0x", password: "p", salt: "s", iterations: 1 })],
    ["hmac", NUL, () => crypto.hmac("sha256\0x", "k", "d")],
    ["Hmac", NUL, () => new crypto.Hmac("sha256\0x", "k")],
    ["jwtVerify algorithms", NUL, () => crypto.jwtVerify(crypto.jwtSign({ a: 1 }, KEY), KEY, { algorithms: ["HS256\0x"] })],
    ["compressBound algo", NUL, () => compress.compressBound(1, { algo: "gzip\0x" })],
    ["Compressor algo", NUL, () => new compress.Compressor({ algo: "gzip\0x" })],
    ["zipPack method", NUL, () => compress.zipPack([{ name: "a", data: "x" }], { method: "store\0x" })],
    ["deflate format", NUL, () => compress.deflate("x", { format: "zlib\0x" })],
    ["CompressionStream", NUL, () => new CompressionStream("gzip\0x")],
    ["DecompressionStream", NUL, () => new DecompressionStream("gzip\0x")],
    ["hotpGenerate algo", NUL, () => otp.hotpGenerate(KEY, 1, { algo: "sha1\0x" })],
    ["totpGenerate algo", NUL, () => otp.totpGenerate(KEY, { algo: "sha1\0x" })],
    ["totpVerify algo", NUL, () => otp.totpVerify(KEY, "000000", { algo: "sha1\0x" })],
    ["hotpMatch algo", NUL, () => otp.hotpMatch(KEY, 1, "000000", { algo: "sha1\0x" })],
    ["Decimal rounding", NUL, () => new decimal.Decimal("1.5").add("1", { rounding: "up\0x" })],
    ["Matcher algo", NUL, () => new matcher.Matcher("a", { algo: "kmp\0x" })],
    ["KNN weights", NUL, () => new ml.KNClassifier(3, "uniform\0x")],
    ["PKCE method", NUL, () => oauth2.generateCodeChallenge("a".repeat(43), "S256\0x")],
    ["Hasher algorithm", NUL, () => new hash.Hasher("sha256\0x")],
    ["xxHash64 as", NUL, () => hash.xxHash64("x", 0, { as: "hex\0x" })],
    ["keyURIBuild type", /type must be/, () => otp.keyURIBuild({ type: "totp\0x", secret: KEY, account: "a" })],
    ["bundlePolicy", NUL, () => new webrtc.RTCPeerConnection({ bundlePolicy: "balanced\0x" })],
    ["rtcpMuxPolicy", NUL, () => new webrtc.RTCPeerConnection({ rtcpMuxPolicy: "require\0x" })],
    ["iceTransportPolicy", NUL, () => new webrtc.RTCPeerConnection({ iceTransportPolicy: "all\0x" })],
    ["SVC kernel", NUL, () => new ml.SVC({ kernel: "rbf\0x" })],
    ["LogisticRegression penalty", NUL, () => new ml.LogisticRegression({ penalty: "l2\0x" })],
    ["LogisticRegression classWeight", NUL, () => new ml.LogisticRegression({ classWeight: "balanced\0x" })],
    ["tarPack type", NUL, () => compress.tarPack([{ name: "a", data: "x", type: "file\0x" }])],
    ["zipPack entry method", NUL, () => compress.zipPack([{ name: "a", data: "x", method: "store\0x" }])],
    ["PKCE verify method", NUL, () => oauth2.verifyCodeChallenge("a".repeat(43), "b".repeat(43), "S256\0x")],
    ["Fetcher url", NUL, () => new scrape.Fetcher({ agent: "a" }).get("http://example.invalid\0.evil.test/")],
    ["Crawl seed", NUL, () => new scrape.Crawl(new scrape.Fetcher({ agent: "a" })).start("http://example.invalid\0.evil.test/")],
];

t.test("a NUL in a name is refused", (a) => {
    for (const [id, re, fn] of cases)
        a.throws(fn, { type: TypeError, message: re }, id);
});

t.test("a NUL in a JWT header alg or algorithms entry is never a match", (a) => {
    a.throws(() => validate.isJWT(jwt, { algs: ["HS256"] }), { type: TypeError, message: NUL }, "header alg");
    const good = b64('{"alg":"HS256"}') + "." + b64("{}") + ".AAAA";
    a.throws(() => validate.isJWT(good, { algs: ["HS256\0x"] }), { type: TypeError, message: NUL }, "list entry");
    a.eq(validate.isJWT(good, { algs: ["HS256"] }), true);
});

t.test("generateCertificate rejects a NUL in the algorithm name and curve", async (a) => {
    await a.rejects(webrtc.RTCPeerConnection.generateCertificate({ name: "ECDSA\0x", namedCurve: "P-256" }), { type: TypeError, message: NUL });
    await a.rejects(webrtc.RTCPeerConnection.generateCertificate({ name: "ECDSA", namedCurve: "P-256\0x" }), { type: TypeError, message: NUL });
});

await t.run();

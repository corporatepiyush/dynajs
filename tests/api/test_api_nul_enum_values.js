// covers: contract dyna:cron.* dyna:dataframe.* dyna:csv.* dyna:crypto.* dyna:docdb.* dyna:file.* dyna:graph.* dyna:http.* dyna:log.* dyna:mathx.* dyna:ml.* dyna:net.* dyna:posix.* dyna:structures.* dyna:sys.* dyna:time.* dyna:unicode.* dyna:xml.* dyna:yaml.* dyna:redis.* dyna:postgres.* dyna:pop3.* dyna:smtp.* dyna:webrtc.* dyna:oauth2.*
// One table for every enum-valued string argument: the plain value is taken, the value followed by
// a NUL and junk is refused with a TypeError, never read as the prefix before the NUL. Where the web
// specs say an unknown enum value is ignored or compared exactly, the NUL value is just unknown.
import * as df from "dyna:dataframe";
import * as csv from "dyna:csv";
import * as crypto from "dyna:crypto";
import * as docdb from "dyna:docdb";
import * as file from "dyna:file";
import * as graph from "dyna:graph";
import * as http from "dyna:http";
import * as log from "dyna:log";
import * as mathx from "dyna:mathx";
import * as ml from "dyna:ml";
import * as oauth2 from "dyna:oauth2";
import * as net from "dyna:net";
import * as posix from "dyna:posix";
import * as structures from "dyna:structures";
import * as sys from "dyna:sys";
import * as time from "dyna:time";
import * as unicode from "dyna:unicode";
import * as xml from "dyna:xml";
import * as yaml from "dyna:yaml";
import { lines } from "dyna:file";
const stream = { lines };
import { Redis } from "dyna:redis";
import { PostgreSQL } from "dyna:postgres";
import { Pop3Client } from "dyna:pop3";
import { CronSchedule, Scheduler } from "dyna:cron";
import { SmtpClient, SmtpServer } from "dyna:smtp";
import * as rtc from "dyna:webrtc";
import * as compress from "dyna:compress";
import * as decimal from "dyna:decimal";
import * as matcher from "dyna:matcher";
import * as otp from "dyna:otp";
import * as proxy from "dyna:proxy";
import * as scrape from "dyna:scrape";
import { suite } from "../lib/kit.js";

const t = suite("test_api_nul_enum_values");
const JUNK = "\0junk";
const frame = () => new df.DataFrame({ a: new Float64Array([2, 1]) });
const ec = crypto.ECDSA.generate("P-256");
const rsa = crypto.RSA.generate(2048);
const sig = crypto.RSA.signPSS("sha256", rsa.privateKey, "m");
const dir = (sys.getEnv("TMPDIR") || ".") + "/nul-enum-" + sys.pid();

const idx = () => { const i = new structures.InvertedIndex(); i.add(1, "a"); return i; };
const coll = () => { const c = new docdb.Database().collection("c"); c.insertOne({ a: 1 }); return c; };
const csr = () => graph.Graph.fromEdges(new Int32Array([0, 1]), new Int32Array([1, 2]));

const rows = [
    ["DataFrame join how", "inner", (v) => new df.DataFrame({ k: new Int32Array([1]) }).JOIN(new df.DataFrame({ k: new Int32Array([1]) }), "k", "k", v)],
    ["DataFrame groupBy agg", "sum", (v) => new df.DataFrame({ k: new Int32Array([1, 2]), a: new Float64Array([2, 1]) }).GROUP_BY_AGG("k", "a", [v])],
    ["DataFrame pivot agg", "sum", (v) => frame().PIVOT("a", "a", "a", v)],
    ["csv column dtype", "f64", (v) => csv.index("a\n1\n").column(0, v)],
    ["csv.parse dtypes", "f64", (v) => csv.parseDataFrame("a\n1\n", { dtypes: { a: v } })],
    ["ECDSA sign format", "der", (v) => crypto.ECDSA.sign("sha256", ec.privateKey, "m", { format: v })],
    ["RSA verifyPSS saltLen", "auto", (v) => crypto.RSA.verifyPSS("sha256", rsa.publicKey, "m", sig, { saltLen: v })],
    ["X509 extension name", "keyUsage", (v) => crypto.X509.generateSelfSigned({ key: ec.privateKey, extensions: [{ name: v, value: "digitalSignature" }] })],
    ["docdb returnDocument", "after", (v) => coll().findOneAndUpdate({ a: 1 }, { $set: { a: 2 } }, { returnDocument: v })],
    ["docdb fullDocument", "default", (v) => coll().watch([], { fullDocument: v }).close()],
    ["linkPrediction method", "jaccard", (v) => csr().linkPrediction([[0, 2]], { method: v })],
    ["CookieSerialize sameSite", "Lax", (v) => http.CookieSerialize("a", "b", { sameSite: v })],
    ["CookieSerialize domain", "a.example", (v) => http.CookieSerialize("a", "b", { domain: v })],
    ["CookieSerialize path", "/p", (v) => http.CookieSerialize("a", "b", { path: v })],
    ["Logger name", "svc", (v) => new log.Logger({ name: v })],
    ["Logger timestamp", "iso", (v) => new log.Logger({ timestamp: v })],
    ["Logger format", "text", (v) => new log.Logger({ format: v })],
    ["rotate frequency", "daily", (v) => new log.Logger({ dest: dir + "/r.log", mkdir: true, rollover: { frequency: v } })],
    ["gammainc tail", "upper", (v) => mathx.gammainc(1, 2, v)],
    ["idivide mode", "floor", (v) => mathx.idivide(7, 2, v)],
    ["NDArray dtype", "float32", (v) => mathx.NDArray.zeros(2, v)],
    ["getWindow name", "hann", (v) => mathx.signal.getWindow(v, 8)],
    ["biquad type", "lowpass", (v) => mathx.signal.biquad(v, 100, { fs: 1000 })],
    ["convolve mode", "same", (v) => mathx.signal.convolve([1, 2], [1], v)],
    ["welch detrend", "constant", (v) => mathx.signal.welch(new Float64Array(16), { nperseg: 8, detrend: v })],
    ["ttest alternative", "less", (v) => mathx.stats.ttest1samp([1, 2, 3], 0, { alternative: v })],
    ["mathx option key", "alternative", (v) => mathx.stats.ttest1samp([1, 2, 3], 0, { [v]: "less" })],
    ["padjust method", "bonferroni", (v) => mathx.stats.pAdjust([0.1, 0.2], v)],
    ["ml predict as", "f64", async (v) => { const m = new ml.KNClassifier(1); await m.fit([[1], [2]], [0, 1]); return m.predict([[1]], undefined, undefined, { as: v }); }],
    ["LengthFieldDecoder endian", "be", (v) => net.LengthFieldDecoder({ width: 4, endian: v })],
    ["posix.signal handler", "ignore", (v) => posix.signal(posix.SIGUSR2, v)],
    ["InvertedIndex mode", "and", (v) => idx().search("a", { mode: v })],
    ["RBTree keys", "string", (v) => new structures.RBTree({ keys: v })],
    ["PatriciaTrie keys", "bytes", (v) => new structures.PatriciaTrie({ keys: v })],
    ["BKDTree type", "f64", (v) => new structures.BKDTree([1, 2], { type: v })],
    ["sys exec encoding", "bytes", (v) => sys.Exec("true", [], { encoding: v })],
    ["sys kill signal", "SIGTERM", async (v) => { const p = new sys.Spawn("sleep", ["30"]); try { p.kill(v); } finally { p.kill("SIGKILL"); await p.wait(); } }],
    ["DateParser locale", "en", (v) => new time.DateParser(v)],
    ["pad align", "center", (v) => unicode.pad("a", 3, { align: v })],
    ["truncate position", "middle", (v) => unicode.truncate("abcdef", 3, { position: v })],
    ["xml entities", "keep", (v) => xml.XMLParse("<a> </a>", { entities: v })],
    ["yaml schema", "core", (v) => yaml.Parse("a: 1", { schema: v })],
    ["lines encoding", "utf-8", async (v) => { for await (const l of stream.lines(new ReadableStream({ start(c) { c.enqueue("a\n"); c.close(); } }), { encoding: v })) return l; }],
    ["Blob endings", "native", (v) => new Blob(["a"], { endings: v })],
    ["Request redirect", "error", (v) => new Request("http://a.example/", { redirect: v })],
    ["toBase64 alphabet", "base64url", (v) => new Uint8Array(2).toBase64({ alphabet: v })],
    ["fromBase64 lastChunkHandling", "strict", (v) => Uint8Array.fromBase64("AAAA", { lastChunkHandling: v })],
    ["windows undersized", "allow-partial", (v) => [...[1, 2, 3].values().windows(2, v)]],
    ["Iterator.zip mode", "strict", (v) => [...Iterator.zip([[1], [2]], { mode: v })]],
    ["truncate from", "left", (v) => "abcdef".truncate(3, v)],
    ["file open flags", "r", async (v) => { const h = await file.async.open("tests/lib/kit.js", { flags: v }); await h.close(); }],
    ["FileHandle seek whence", "set", async (v) => { const h = await file.async.open("tests/lib/kit.js"); try { h.seek(0, v); } finally { await h.close(); } }],
    ["Redis event name", "push", (v) => { const c = new Redis(); try { c.on(v, () => {}); } finally { c.close(); } }],
    ["PostgreSQL event name", "notice", (v) => { const c = new PostgreSQL({ host: "127.0.0.1", port: 1 }); try { c.on(v, () => {}); } finally { c.close(); } }],
    ["CronSchedule dayMatch", "or", (v) => new CronSchedule("* * * * *", { dayMatch: v })],
    ["Scheduler overlap", "skip", (v) => new Scheduler({ overlap: v })],
    ["Scheduler catchUp", "skip", (v) => new Scheduler({ catchUp: v })],
    ["Pop3 mechanism", "PLAIN", (v) => { new Pop3Client({ host: "127.0.0.1", port: 1, user: "u", pass: "p", tls: "none", insecureAuth: true, mechanisms: [v] }).close(); }],
    ["Smtp mechanism", "PLAIN", (v) => { new SmtpClient({ host: "127.0.0.1", port: 1, user: "u", pass: "p", tls: "none", insecureAuth: true, mechanisms: [v] }).close(); }],
    ["SmtpServer disabled extension", "PIPELINING", (v) => { new SmtpServer({ port: 0, disable: [v] }).close(); }],
    ["codeChallengeMethod", "S256", (v) => oauth2.buildAuthorizationUrl({ authorizationEndpoint: "https://a.example/a", clientId: "c", redirectUri: "https://a.example/cb", state: "s", codeChallenge: "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM", codeChallengeMethod: v })],
    ["X509 san", "a.example", (v) => crypto.X509.generateSelfSigned({ key: ec.privateKey, sans: [v] })],
    ["addTransceiver direction", "sendonly", (v) => withPc((pc) => pc.addTransceiver("audio", { direction: v }))],
    ["addTransceiver kind", "audio", (v) => withPc((pc) => pc.addTransceiver(v))],
    ["generateCertificate algorithm", "ECDSA", (v) => rtc.RTCPeerConnection.generateCertificate({ name: v, namedCurve: "P-256" })],
];

const webidl = new Set(["Blob endings", "Request redirect", "toBase64 alphabet", "fromBase64 lastChunkHandling",
    "windows undersized", "Iterator.zip mode", "truncate from", "addTransceiver direction", "addTransceiver kind",
    "generateCertificate algorithm", "mathx option key"]);
const refusedOtherwise = new Set(["docdb fullDocument", "rotate frequency"]);

const strictRows = [
    ["Decimal rounding", "up", (v) => new decimal.Decimal("1.25").round(1, v)],
    ["Compressor algo", "gzip", (v) => new compress.Compressor({ algo: v }).close()],
    ["compressBound algo", "gzip", (v) => compress.compressBound(1, { algo: v })],
    ["TarPack type", "file", (v) => compress.TarPack([{ name: "a", data: "x", type: v }])],
    ["Matcher algo", "kmp", (v) => new matcher.Matcher("a", { algo: v })],
    ["HOTPGenerate algo", "sha1", (v) => otp.HOTPGenerate("k".repeat(32), 1, { algo: v })],
    ["KNN weights", "uniform", (v) => new ml.KNClassifier(3, v)],
    ["SVC kernel", "rbf", (v) => new ml.SVC({ kernel: v })],
    ["LogisticRegression penalty", "l2", (v) => new ml.LogisticRegression({ penalty: v })],
    ["LogisticRegression classWeight", "balanced", (v) => new ml.LogisticRegression({ classWeight: v })],
    ["XXHash64 as", "hex", (v) => crypto.XXHash64("x", 0, { as: v })],
    ["HTTPServer host", "127.0.0.1", (v) => new http.HTTPServer({ port: 0, host: v }).close()],
    ["HTTPServerAsync host", "127.0.0.1", (v) => new http.HTTPServerAsync({ port: 0, host: v }).close()],
    ["App host", "127.0.0.1", (v) => new http.App({ port: 0, host: v }).close()],
    ["App proxy upstream host", "127.0.0.1", (v) => { const x = new http.App({ port: 0 }); try { x.proxy("/p", { host: v, port: 9 }); } finally { x.close(); } }],
    ["TCPProxy upstream host", "127.0.0.1", (v) => new proxy.TCPProxy({ port: 0, upstream: { host: v, port: 9 } }).close()],
    ["verifyCodeChallenge method", "plain", (v) => oauth2.verifyCodeChallenge("a".repeat(43), "a".repeat(43), v)],
    ["csv string list entry", "a", (v) => csv.parseDataFrame("a,b\n1,2\n", { columns: [v] })],
];

const arrayOnly = [
    ["Crawl seed", (v) => new scrape.Crawl(new scrape.Fetcher({ agent: "a" })).start(v)],
    ["Fetcher url", (v) => new scrape.Fetcher({ agent: "a" }).get(v)],
];

const withPc = (fn) => { const pc = new rtc.RTCPeerConnection(); try { return fn(pc); } finally { pc.close(); } };

const settle = async (fn) => { try { await fn(); return null; } catch (e) { return e; } };

t.test("the plain value is taken and the value with a NUL tail is a TypeError", async (a) => {
    for (const [id, good, fn] of rows) {
        const ok = await settle(() => fn(good));
        a.ok(ok === null, id + ": " + good + " is accepted (got " + ok + ")");
        const bad = await settle(() => fn(good + JUNK));
        a.ok(bad instanceof TypeError, id + ": a NUL tail is refused (got " + bad + ")");
    }
});

t.test("an array holding the value is a TypeError, never read as the value", async (a) => {
    for (const [id, good, fn] of rows.concat(strictRows)) {
        if (webidl.has(id)) continue;
        if (strictRows.some((r) => r[0] === id)) {
            const ok = await settle(() => fn(good));
            a.ok(ok === null, id + ": " + good + " is accepted (got " + ok + ")");
        }
        const bad = await settle(() => fn([good]));
        const typed = (e) => refusedOtherwise.has(id) ? e !== null : e instanceof TypeError;
        a.ok(typed(bad), id + ": [value] is refused (got " + bad + ")");
        const obj = await settle(() => fn({ toString: () => good }));
        a.ok(typed(obj), id + ": an object with toString is refused (got " + obj + ")");
    }
    for (const [id, fn] of arrayOnly) {
        const bad = await settle(() => fn(["http://example.invalid/"]));
        a.ok(bad instanceof TypeError, id + ": an array is refused (got " + bad + ")");
    }
});

t.test("a throwing getter or toString is never called for a string argument", async (a) => {
    let calls = 0;
    const hostile = { toString: () => { calls++; throw new Error("boom"); }, valueOf: () => { calls++; throw new Error("boom"); } };
    for (const [id, , fn] of rows.concat(strictRows)) {
        if (webidl.has(id)) continue;
        calls = 0;
        const bad = await settle(() => fn(hostile));
        a.ok((refusedOtherwise.has(id) ? bad !== null : bad instanceof TypeError) && calls === 0, id + ": refused without running user code (calls " + calls + ", got " + bad + ")");
    }
});

t.test("specs that ignore an unknown value or compare names exactly treat a NUL tail as unknown", async (a) => {
    a.eq(new DOMException("m", "AbortError").code, 20, "DOMException code");
    a.eq(new DOMException("m", "AbortError" + JUNK).code, 0, "DOMException code with a NUL tail");
    const e = new RangeError("m");
    a.eq(structuredClone(e).name, "RangeError", "clone keeps a known name");
    Object.defineProperty(e, "name", { value: "RangeError" + JUNK, configurable: true });
    a.eq(structuredClone(e).name, "Error", "clone treats a name with a NUL tail as unknown");
    withPc((pc) => {
        const tr = pc.addTransceiver("audio");
        tr.direction = "inactive" + JUNK;
        a.eq(tr.direction, "sendrecv", "transceiver direction ignores a NUL tail");
        tr.direction = "inactive";
        a.eq(tr.direction, "inactive", "transceiver direction takes the plain value");
        const track = tr.receiver.track;
        track.contentHint = "speech" + JUNK;
        a.eq(track.contentHint, "", "contentHint ignores a NUL tail");
        track.contentHint = "speech";
        a.eq(track.contentHint, "speech", "contentHint takes the plain value");
        const dc = pc.createDataChannel("d");
        const before = dc.binaryType;
        const other = before === "blob" ? "arraybuffer" : "blob";
        dc.binaryType = other + JUNK;
        a.eq(dc.binaryType, before, "binaryType ignores a NUL tail");
        dc.binaryType = other;
        a.eq(dc.binaryType, other, "binaryType takes the plain value");
    });
    const pc = new rtc.RTCPeerConnection();
    try {
        const tr = pc.addTransceiver("audio");
        const p = tr.sender.getParameters();
        let same = null;
        try { await tr.sender.setParameters(p); } catch (e) { same = e; }
        a.eq(same, null, "setParameters takes its own parameters back");
        const q = tr.sender.getParameters();
        q.rtcp = { ...q.rtcp, cname: q.rtcp.cname + JUNK };
        let changed = null;
        try { await tr.sender.setParameters(q); } catch (e) { changed = e; }
        a.eq(changed && changed.name, "InvalidModificationError", "a cname with a NUL tail is a changed cname");
        let plain = 0, tail = 0;
        pc.addEventListener("signalingstatechange", () => plain++);
        pc.addEventListener("signalingstatechange" + JUNK, () => tail++);
        await pc.setLocalDescription();
        a.eq(plain, 1, "the signalingstatechange listener runs");
        a.eq(tail, 0, "a listener for the type plus a NUL tail does not");
    } finally {
        pc.close();
    }
    a.eq(rtc.RTCRtpSender.getCapabilities("audio" + JUNK), null, "getCapabilities of an unknown kind");
    a.ok(rtc.RTCRtpSender.getCapabilities("audio") !== null, "getCapabilities of audio");
    const r = new FileReader();
    let loads = 0;
    r.addEventListener("load" + JUNK, () => loads++);
    await new Promise((done) => { r.onloadend = done; r.readAsText(new Blob(["x"])); });
    a.eq(loads, 0, "a FileReader listener for load plus a NUL tail is not a load listener");
    const sign = (iss) => crypto.JWTSign({ iss }, "k".repeat(32), { alg: "HS256" });
    const verify = (iss) => oauth2.verifyJWT(sign("https://a.example"), "k".repeat(32), { algorithms: ["HS256"], iss });
    a.eq(verify("https://a.example").iss, "https://a.example", "verifyJWT takes the issuer");
    a.throws(() => verify("https://a.example" + JUNK), {}, "an expected issuer with a NUL tail does not match");
});

await t.run();
sys.Exec("rm", ["-rf", dir]);

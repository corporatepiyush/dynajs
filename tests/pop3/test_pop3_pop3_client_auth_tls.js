// covers: dyna:pop3.Pop3Client
// test_pop3_pop3_client_auth_tls.js -- connect-phase matrix against pop3_fake.js: RFC 5034 AUTH with every SASL mechanism (SCRAM-SHA-1/256/512
// computed by a JS SCRAM server, PLAIN, LOGIN, OAUTHBEARER, XOAUTH2), the 255-octet AUTH line rule (initial response after "+ "),
// USER/PASS, APOP only when listed, cleartext refusal for every credential path, SCRAM signature/final/iteration failures, RFC 6856 UTF8,
// RFC 2595 STLS through a plaintext -> TLS relay (CAPA discarded and re-fetched, nothing but CAPA/STLS in cleartext), STLS injection, and
// implicit TLS (995 semantics).
import { suite } from "../lib/kit.js";
import { Pop3Client } from "dyna:pop3";
import { TCPServer } from "dyna:net";
import { fakePop3, latin1 } from "./pop3_fake.js";
import { testCert, stopStarted } from "../lib/services.js";

const t = suite("test_pop3_pop3_client_auth_tls");
const base = (f, o = {}) => ({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil", connectTimeoutMs: 5000, ...o });
const cert = testCert();
const creds = (f) => f.st.cmds.filter((x) => /^(AUTH|USER|PASS|APOP|SASL) /.test(x));

t.after(async () => { await stopStarted(); });

for (const mech of ["SCRAM-SHA-1", "SCRAM-SHA-256", "SCRAM-SHA-512"]) {
    t.test(`${mech} with an initial response`, async (a) => {
        const f = fakePop3({ caps: ["SASL " + mech, "USER"] });
        const c = new Pop3Client(base(f));
        await c.connect();
        a.eq(f.st.mech, mech);
        a.ok(f.st.ir !== undefined, "RFC 5034 initial response on the AUTH line");
        a.ok(f.st.authed, "server verified the proof");
        a.ok(!f.st.cmds.some((x) => x.startsWith("USER ")), "SASL preferred over USER");
        await c.close();
        f.close();
    });
}

t.test("SCRAM failures: wrong password, bad server signature (client sends *), +OK without server-final, iterations over the cap", async (a) => {
    const f = fakePop3({ caps: ["SASL SCRAM-SHA-256"] });
    const e0 = await a.rejects(new Pop3Client(base(f, { pass: "wrong" })).connect(), { code: "POP3_AUTH" });
    a.eq(e0 && e0.responseCode, undefined, "no AUTH-RESP-CODE, no responseCode");
    f.close();
    const g = fakePop3({ caps: ["SASL SCRAM-SHA-256"], badsig: true });
    await a.rejects(new Pop3Client(base(g)).connect(), { code: "POP3_AUTH" });
    a.ok(g.st.cmds.includes("SASL *"), "cancel with * on a bad server signature: " + JSON.stringify(g.st.cmds));
    g.close();
    const k = fakePop3({ caps: ["SASL SCRAM-SHA-256"], skipFinal: true });
    const e2 = await a.rejects(new Pop3Client(base(k)).connect(), { code: "POP3_AUTH" });
    a.match(e2 && e2.message, /without proving/);
    k.close();
    const h = fakePop3({ caps: ["SASL SCRAM-SHA-256"], iterations: 8192 });
    await a.rejects(new Pop3Client(base(h, { scramMaxIterations: 4096 })).connect(), { code: "POP3_AUTH" });
    h.close();
    const r = fakePop3({ caps: ["SASL PLAIN", "AUTH-RESP-CODE"] });
    const e3 = await a.rejects(new Pop3Client(base(r, { pass: "bad" })).connect(), { code: "POP3_AUTH" });
    a.eq(e3 && e3.responseCode, "AUTH", "AUTH-RESP-CODE exposes [AUTH]");
    r.close();
});

t.test("PLAIN, LOGIN (prompts by order), mechanisms filter", async (a) => {
    const f = fakePop3({ caps: ["SASL PLAIN"] });
    const c = new Pop3Client(base(f, { authzid: "admin" }));
    await c.connect();
    a.deep(f.st.plain, ["admin", "user", "pencil"]);
    await c.close();
    f.close();
    const g = fakePop3({ caps: ["SASL LOGIN"] });
    const d = new Pop3Client(base(g));
    await d.connect();
    a.deep(g.st.login, ["user", "pencil"]);
    a.ok(g.st.cmds.includes("AUTH LOGIN"), "LOGIN has no initial response");
    await d.close();
    g.close();
    const h = fakePop3({ caps: ["SASL PLAIN SCRAM-SHA-256", "USER"] });
    const e = new Pop3Client(base(h, { mechanisms: ["USER"] }));
    await e.connect();
    a.ok(h.st.cmds.includes("USER user") && !h.st.cmds.some((x) => x.startsWith("AUTH")), "mechanisms restricts the choice");
    await e.close();
    h.close();
    const k = fakePop3({ caps: ["SASL CRAM-MD5"] });
    await a.rejects(new Pop3Client(base(k)).connect(), { code: "POP3_AUTH" }, "no common mechanism (USER not advertised)");
    a.eq(creds(k).length, 0);
    k.close();
});

t.test("OAUTHBEARER and XOAUTH2 (RFC 7628); an AUTH line over 255 octets sends the response after the empty challenge", async (a) => {
    const f = fakePop3({ caps: ["SASL OAUTHBEARER XOAUTH2"] });
    const c = new Pop3Client(base(f, { pass: undefined, token: "tok123" }));
    await c.connect();
    a.eq(f.st.mech, "OAUTHBEARER");
    a.eq(atob(f.st.ir), `n,a=user,\x01host=127.0.0.1\x01port=${f.port}\x01auth=Bearer tok123\x01\x01`);
    await c.close();
    f.close();
    const g = fakePop3({ caps: ["SASL XOAUTH2"] });
    const big = "T".repeat(300);
    const d = new Pop3Client(base(g, { pass: undefined, token: big }));
    await d.connect();
    a.eq(g.st.mech, "XOAUTH2");
    a.ok(g.st.cmds.includes("AUTH XOAUTH2"), "no initial response on a line that would exceed 255 octets: " + JSON.stringify(g.st.cmds.map((x) => x.slice(0, 40))));
    a.eq(atob(g.st.saslResp), `user=user\x01auth=Bearer ${big}\x01\x01`);
    a.ok(g.st.writes.every((w) => w.split("\r\n").every((l) => !l.startsWith("AUTH") || l.length + 2 <= 255)));
    await d.close();
    g.close();
    const h = fakePop3({ caps: ["SASL OAUTHBEARER"], on(cmd, x) { if (cmd.verb === "AUTH") { x.sasl = async (line) => { x.sasl = null; return line === "AQ==" ? "-ERR [AUTH] invalid token" : "-ERR expected AQ=="; }; return "+ " + btoa('{"status":"invalid_token"}'); } } });
    await a.rejects(new Pop3Client(base(h, { pass: undefined, token: "bad" })).connect(), { code: "POP3_AUTH" });
    a.ok(h.st.cmds.includes("SASL AQ=="), "error challenge answered with AQ==");
    h.close();
});

t.test("APOP only when listed; refused without a valid greeting timestamp; USER/PASS rules (SP, 255 octets, UTF8 USER)", async (a) => {
    const f = fakePop3({ caps: ["USER"] });
    const c = new Pop3Client(base(f));
    await c.connect();
    a.ok(!f.st.cmds.some((x) => x.startsWith("APOP")), "APOP is never chosen by default");
    await c.close();
    f.close();
    const g = fakePop3({ caps: ["USER"] });
    const d = new Pop3Client(base(g, { mechanisms: ["APOP", "USER"] }));
    await d.connect();
    a.ok(g.st.cmds.some((x) => x.startsWith("APOP user ")) && g.st.authed, "APOP chosen before USER when listed");
    await d.close();
    g.close();
    for (const gr of ["+OK ready", "+OK ready <no-at-sign>", "+OK ready <a b@c>", "+OK <@x>"]) {
        const h = fakePop3({ caps: ["USER"], greeting: gr });
        await a.rejects(new Pop3Client(base(h, { mechanisms: ["APOP"] })).connect(), { code: "POP3_AUTH" }, gr);
        a.eq(creds(h).length, 0, "nothing sent for " + gr);
        h.close();
    }
    const k = fakePop3({ caps: ["USER"], anyUser: true });
    await a.rejects(new Pop3Client(base(k, { user: "a b" })).connect(), { code: "POP3_AUTH" }, "SP in USER");
    await a.rejects(new Pop3Client(base(k, { pass: "p".repeat(250) })).connect(), { code: "POP3_AUTH" }, "PASS line over 255 octets");
    await a.rejects(new Pop3Client(base(k, { user: "jörg" })).connect(), { code: "POP3_AUTH" }, "non-ASCII without UTF8 USER");
    a.ok(!k.st.cmds.some((x) => / a b$|jÃ/.test(x)), "never on the wire");
    k.close();
    const u = fakePop3({ caps: ["USER", "UTF8 USER"], user: "jÃ¶rg" });
    const e = new Pop3Client(base(u, { user: "jörg" }));
    await e.connect();
    a.ok(u.st.utf8, "UTF8 sent when offered (RFC 6856)");
    a.ok(u.st.cmds.includes("USER jÃ¶rg"), "UTF-8 user name with UTF8 USER");
    await e.close();
    u.close();
    const v = fakePop3({ caps: ["USER", "UTF8"] });
    const q = new Pop3Client(base(v, { meta: { utf8: false } }));
    await q.connect();
    a.ok(!v.st.cmds.includes("UTF8"), "meta.utf8 false");
    await q.close();
    v.close();
});

t.test("cleartext refusal: every credential path (SASL incl. SCRAM, APOP, USER) without TLS sends nothing", async (a) => {
    for (const [caps, mechs] of [[["SASL PLAIN"], undefined], [["SASL SCRAM-SHA-256"], undefined], [["USER"], undefined], [["USER"], ["APOP"]]]) {
        const f = fakePop3({ caps });
        await a.rejects(new Pop3Client(base(f, { insecureAuth: false, mechanisms: mechs })).connect(), { code: "POP3_AUTH" });
        a.eq(creds(f).length, 0, JSON.stringify(caps) + " " + JSON.stringify(f.st.cmds));
        f.close();
    }
});

t.test("greeting -ERR; STLS required but absent; CAPA unsupported in starttls mode; STLS -ERR", async (a) => {
    const f = fakePop3({ greeting: "-ERR [SYS/TEMP] go away" });
    const e = await a.rejects(new Pop3Client(base(f)).connect(), { code: "POP3_CONNECTION" });
    a.match(e && e.message, /go away/);
    f.close();
    const g = fakePop3({ caps: ["USER"] });
    await a.rejects(new Pop3Client(base(g, { tls: "starttls" })).connect(), { code: "POP3_TLS" });
    a.deep(g.st.cmds, ["CAPA"], "nothing but CAPA in cleartext");
    g.close();
    const h = fakePop3({ caps: null });
    await a.rejects(new Pop3Client(base(h, { tls: "starttls" })).connect(), { code: "POP3_TLS" });
    h.close();
    const k = fakePop3({ caps: ["STLS", "USER"] });
    await a.rejects(new Pop3Client(base(k, { tls: "starttls" })).connect(), { code: "POP3_TLS" });
    a.deep(k.st.cmds, ["CAPA", "STLS"]);
    k.close();
});

t.test("STLS injection: bytes after +OK abort before any TLS (same segment and a late segment)", async (a) => {
    const f = fakePop3({ caps: ["STLS", "USER"], on(cmd) { if (cmd.verb === "STLS") return "+OK begin\r\n+OK injected"; } });
    await a.rejects(new Pop3Client(base(f, { tls: "starttls" })).connect(), { code: "POP3_TLS" });
    a.ok(!f.st.writes.some((w) => w.charCodeAt(0) === 0x16), "no ClientHello after the injection");
    a.eq(creds(f).length, 0);
    f.close();
    const g = fakePop3({ caps: ["STLS", "USER"], on(cmd, x) { if (cmd.verb === "STLS") { x.send("+OK begin\r\n"); setTimeout(() => x.send("+OK late\r\n"), 2); return null; } } });
    await a.rejects(new Pop3Client(base(g, { tls: "starttls" })).connect(), { code: "POP3_TLS" });
    a.eq(creds(g).length, 0, "no credentials after a late injection");
    g.close();
});

t.test("STLS through a plaintext->TLS relay: CAPA re-fetched over TLS, then AUTH; early commands never in cleartext", async (a) => {
    if (!cert) a.skip("openssl could not make a test certificate");
    const inner = fakePop3({ greeting: null, caps: ["SASL PLAIN", "PIPELINING", "TOP"], tls: { cert: cert.cert, key: cert.key } });
    const outer = fakePop3({
        caps: ["STLS", "UIDL"],
        on(cmd, x) {
            if (cmd.verb !== "STLS") return cmd.verb === "CAPA" ? undefined : "-ERR cleartext " + cmd.verb;
            const q = [];
            let up = null;
            x.pipe = (b) => { outer.st.writes.push(latin1(b)); if (up) up.write(b); else q.push(b.slice()); };
            TCPServer.connect({ host: "127.0.0.1", port: inner.port }, {
                connect(u) { up = u; for (const b of q) u.write(b); },
                data(u, b) { try { x.c.write(b); } catch (e) {} },
                close() { try { x.c.close(); } catch (e) {} },
            });
            return "+OK Begin TLS negotiation";
        },
    });
    const c = new Pop3Client(base(outer, { tls: "starttls", insecureAuth: false, ca: cert.ca, servername: "localhost" }));
    const cp = c.connect(), np = c.noop();
    await cp;
    await np;
    a.deep(outer.st.cmds, ["CAPA", "STLS"], "cleartext: CAPA and STLS only");
    a.ok(outer.st.writes.some((w) => w.charCodeAt(0) === 0x16), "TLS records went through the relay");
    a.eq(inner.st.cmds[0], "CAPA", "CAPA re-issued over TLS");
    a.eq(inner.st.mech, "PLAIN", "AUTH inside TLS");
    const iA = inner.st.cmds.findIndex((x) => x.startsWith("AUTH ")), iN = inner.st.cmds.indexOf("NOOP");
    a.ok(iN > iA, "the early NOOP goes out only after AUTH: " + JSON.stringify(inner.st.cmds));
    a.ok(!("STLS" in c.capabilities) && "TOP" in c.capabilities, "pre-TLS capabilities discarded");
    await c.close();
    outer.close();
    inner.close();
});

t.test("implicit TLS with a pinned CA; wrong servername fails POP3_TLS", async (a) => {
    if (!cert) a.skip("openssl could not make a test certificate");
    const f = fakePop3({ caps: ["SASL PLAIN"], tls: { cert: cert.cert, key: cert.key } });
    const c = new Pop3Client(base(f, { tls: "implicit", insecureAuth: false, ca: cert.ca, servername: "localhost" }));
    await c.connect();
    a.eq(f.st.mech, "PLAIN");
    await c.close();
    await a.rejects(new Pop3Client(base(f, { tls: "implicit", ca: cert.ca, servername: "wrong.example" })).connect(), { code: "POP3_TLS" });
    f.close();
});

// F-POP3-GM-QUIT: GreenMail answers QUIT with +OK and closes at once; over TLS the +OK record and close_notify arrive in one
// read, the aio layer reports close_notify as an error right after the +OK is handed over and while its parse job is still
// running, and the client failed close() with "the connection ended before QUIT was acknowledged". A reply that arrived before
// the link dropped is processed first (RFC 1939 6: the +OK commits); the same holds for a -ERR to the login followed by the
// close: POP3_AUTH, not POP3_CONNECTION. The server runs in a worker (pop3_fake_worker.js) and this thread blocks while it
// sends the reply and closes, so both reach the socket before the client reads: the race is forced on every iteration.
const W = import.meta.url.replace(/^file:\/\//, "").replace(/[^/]*$/, "pop3_fake_worker.js");
const sab = new SharedArrayBuffer(4), flag = new Int32Array(sab);
const spinUntil = (want, ms) => { const t = Date.now() + ms; while (Atomics.load(flag, 0) !== want && Date.now() < t); return Atomics.load(flag, 0) === want; };
const raceServer = (verb, reply) => new Promise((res) => { const w = new Worker(W); w.onmessage = (m) => { w.onmessage = null; res({ w, port: m.data.port }); }; w.postMessage({ sab, cert: cert.cert, key: cert.key, verb, reply }); });
const raceStop = (w) => new Promise((res) => { w.onmessage = (m) => { w.onmessage = null; res(m.data); }; w.postMessage({ stop: true }); });
const forced = async (a, p) => {
    const t = Date.now() + 10000;
    while (Atomics.load(flag, 0) !== 1 && Date.now() < t) await new Promise((r) => setTimeout(r, 1));
    a.eq(Atomics.load(flag, 0), 1, "the server thread reached the scripted verb");
    Atomics.store(flag, 0, 2);
    a.ok(spinUntil(3, 5000), "the server sent the reply and closed while this thread was blocked");
    const t2 = Date.now() + 30;
    while (Date.now() < t2);
    return p;
};

t.test("implicit TLS: +OK to QUIT with the close in the same read resolves close(); a close before +OK is POP3_CONNECTION", async (a) => {
    if (!cert) a.skip("openssl could not make a test certificate");
    const { w, port } = await raceServer("QUIT", "+OK bye\r\n");
    for (let i = 0; i < 20; i++) {
        Atomics.store(flag, 0, 0);
        const c = new Pop3Client(base({ port }, { tls: "implicit", insecureAuth: false, ca: cert.ca, servername: "localhost" }));
        await c.connect();
        a.eq((await c.stat()).count, 2);
        await c.dele(1);
        await forced(a, c.close());
    }
    a.deep((await raceStop(w)).committed, [1], "the QUIT that committed was acknowledged");
    const g = fakePop3({ caps: ["SASL PLAIN"], tls: { cert: cert.cert, key: cert.key }, on: (cmd, x) => { if (cmd.verb !== "QUIT") return undefined; x.close(); return null; } });
    const c = new Pop3Client(base(g, { tls: "implicit", insecureAuth: false, ca: cert.ca, servername: "localhost" }));
    await c.connect();
    await a.rejects(c.close(), { code: "POP3_CONNECTION", message: /before QUIT was acknowledged/ });
    g.close();
});

t.test("implicit TLS: a refused login with the close in the same read is POP3_AUTH with the server text", async (a) => {
    if (!cert) a.skip("openssl could not make a test certificate");
    const { w, port } = await raceServer("AUTH", "-ERR [AUTH] invalid credentials\r\n");
    for (let i = 0; i < 20; i++) {
        Atomics.store(flag, 0, 0);
        const p = new Pop3Client(base({ port }, { tls: "implicit", insecureAuth: false, ca: cert.ca, servername: "localhost" })).connect();
        p.catch(() => {});
        await a.rejects(forced(a, p), { code: "POP3_AUTH", message: /invalid credentials/ });
    }
    await raceStop(w);
});

await t.run();

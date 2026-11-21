// covers: dyna:imap.ImapClient
// test_imap_imap_client_auth_tls.js -- connect-phase matrix against imap_fake.js: every SASL mechanism (RFC 5802/7677
// SCRAM, RFC 4616 PLAIN, RFC 7628 OAUTHBEARER, XOAUTH2), SASL-IR on and off (RFC 4959), the LOGIN command and
// LOGINDISABLED, cleartext refusal (every mechanism, SCRAM included), SCRAM server-signature and iteration-cap failures, greeting BYE/PREAUTH,
// STARTTLS (RFC 9051 6.2.1: capabilities discarded and re-fetched; bytes after the tagged OK are an injection)
// through a plaintext -> TLS relay, and implicit TLS.
import { suite } from "../lib/kit.js";
import { ImapClient } from "dyna:imap";
import { TCPServer } from "dyna:net";
import { fakeImap, latin1 } from "./imap_fake.js";
import { testCert, stopStarted } from "../lib/services.js";

const t = suite("test_imap_imap_client_auth_tls");
const base = (f, o = {}) => ({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil", connectTimeoutMs: 5000, ...o });
const cert = testCert();

t.after(async () => { await stopStarted(); });

for (const mech of ["SCRAM-SHA-1", "SCRAM-SHA-256", "SCRAM-SHA-512"]) {
    for (const ir of [true, false]) {
        t.test(`${mech} ${ir ? "with" : "without"} SASL-IR`, async (a) => {
            const f = fakeImap({ caps: `IMAP4rev1 AUTH=${mech} ${ir ? "SASL-IR" : ""}`.trim() });
            const c = new ImapClient(base(f));
            await c.connect();
            a.eq(f.st.mech, mech);
            a.eq(f.st.ir !== undefined, ir, "initial response on the command line iff SASL-IR");
            a.ok(f.st.authed, "server verified the proof");
            await c.close();
            f.close();
        });
    }
}

t.test("SCRAM failures: wrong password, bad server signature, iterations above scramMaxIterations", async (a) => {
    const f = fakeImap({ caps: "IMAP4rev2 AUTH=SCRAM-SHA-256" });
    await a.rejects(new ImapClient(base(f, { pass: "wrong" })).connect(), { code: "IMAP_AUTH" });
    f.close();
    const g = fakeImap({ caps: "IMAP4rev2 AUTH=SCRAM-SHA-256", badsig: true });
    const e = await a.rejects(new ImapClient(base(g)).connect(), { code: "IMAP_AUTH" });
    a.ok(g.st.cmds.includes("SASL *"), "client cancels with * on a bad server signature: " + JSON.stringify(g.st.cmds));
    g.close();
    const k = fakeImap({ caps: "IMAP4rev2 AUTH=SCRAM-SHA-256", skipFinal: true });
    const e2 = await a.rejects(new ImapClient(base(k)).connect(), { code: "IMAP_AUTH" }, "OK without server-final");
    a.match(e2 && e2.message, /without proving/);
    k.close();
    const h = fakeImap({ caps: "IMAP4rev2 AUTH=SCRAM-SHA-256", iterations: 8192 });
    await a.rejects(new ImapClient(base(h, { scramMaxIterations: 4096 })).connect(), { code: "IMAP_AUTH" });
    h.close();
});

t.test("PLAIN with SASL-IR, with authzid; empty-response forms", async (a) => {
    const f = fakeImap({ caps: "IMAP4rev1 AUTH=PLAIN SASL-IR" });
    const c = new ImapClient(base(f, { authzid: "admin" }));
    await c.connect();
    a.deep(f.st.plain, ["admin", "user", "pencil"]);
    await c.close();
    f.close();
    const g = fakeImap({ caps: "IMAP4rev1 AUTH=PLAIN" });
    const d = new ImapClient(base(g));
    await d.connect();
    a.ok(g.st.ir === undefined && g.st.cmds.some((x) => x.startsWith("SASL ")), "continuation-carried PLAIN");
    await d.close();
    g.close();
});

t.test("OAUTHBEARER and XOAUTH2 initial responses (RFC 7628 3.1)", async (a) => {
    const f = fakeImap({ caps: "IMAP4rev1 AUTH=OAUTHBEARER AUTH=XOAUTH2 SASL-IR" });
    const c = new ImapClient(base(f, { pass: undefined, token: "tok123" }));
    await c.connect();
    a.eq(f.st.mech, "OAUTHBEARER");
    a.eq(atob(f.st.ir), `n,a=user,\x01host=127.0.0.1\x01port=${f.port}\x01auth=Bearer tok123\x01\x01`);
    await c.close();
    f.close();
    const g = fakeImap({ caps: "IMAP4rev1 AUTH=XOAUTH2 SASL-IR" });
    const d = new ImapClient(base(g, { pass: undefined, token: "tok123" }));
    await d.connect();
    a.eq(g.st.mech, "XOAUTH2");
    a.eq(atob(g.st.ir), "user=user\x01auth=Bearer tok123\x01\x01");
    await d.close();
    g.close();
    const h = fakeImap({
        caps: "IMAP4rev1 AUTH=OAUTHBEARER SASL-IR",
        on(cmd, x) { if (cmd.verb === "AUTHENTICATE") { x.sasl = async (line) => { x.sasl = null; return line === "AQ==" ? "$T NO [AUTHENTICATIONFAILED] invalid token" : "$T BAD expected AQ=="; }; return "+ " + btoa('{"status":"invalid_token"}'); } },
    });
    const e = await a.rejects(new ImapClient(base(h, { pass: undefined, token: "bad" })).connect(), { code: "IMAP_AUTH" });
    a.ok(h.st.cmds.includes("SASL AQ=="), "error challenge answered with AQ== (%x01)");
    a.eq(e && e.responseCode, "AUTHENTICATIONFAILED");
    h.close();
});

t.test("LOGIN command fallback, LOGINDISABLED, mechanisms filter, cleartext refusal", async (a) => {
    const f = fakeImap({ caps: "IMAP4rev1" });
    const c = new ImapClient(base(f, { pass: 'p"w\\x' }));
    await c.connect();
    a.eq(f.st.login, 'user "p\\"w\\\\x"', "LOGIN with quoted-string escaping");
    await c.close();
    f.close();
    const u = fakeImap({ caps: "IMAP4rev1", pass: "p\u00e4ss" });
    const cu = new ImapClient(base(u, { pass: "p\u00e4ss" }));
    await cu.connect();
    a.match(u.st.login, /^user \{5\}\r\np\u00c3\u00a4ss$/, "8-bit password: synchronizing literal during setup (no LITERAL+)");
    await cu.close();
    u.close();
    const g = fakeImap({ caps: "IMAP4rev1 LOGINDISABLED" });
    await a.rejects(new ImapClient(base(g)).connect(), { code: "IMAP_AUTH" });
    a.ok(!g.st.cmds.some((x) => / LOGIN /.test(x)), "no LOGIN under LOGINDISABLED");
    g.close();
    const h = fakeImap({ caps: "IMAP4rev1 AUTH=PLAIN AUTH=SCRAM-SHA-256" });
    const d = new ImapClient(base(h, { mechanisms: ["PLAIN"] }));
    await d.connect();
    a.eq(h.st.mech, "PLAIN", "mechanisms restricts the choice");
    await d.close();
    h.close();
    const k = fakeImap({ caps: "IMAP4rev1 AUTH=PLAIN" });
    await a.rejects(new ImapClient(base(k, { insecureAuth: false })).connect(), { code: "IMAP_AUTH" });
    a.eq(k.st.cmds.filter((x) => /AUTHENTICATE|LOGIN/.test(x)).length, 0, "no credentials on cleartext");
    k.close();
    const sc = fakeImap({ caps: "IMAP4rev2 AUTH=SCRAM-SHA-256 AUTH=SCRAM-SHA-512" });
    await a.rejects(new ImapClient(base(sc, { insecureAuth: false })).connect(), { code: "IMAP_AUTH" });
    a.eq(sc.st.cmds.filter((x) => /AUTHENTICATE|LOGIN/.test(x)).length, 0, "SCRAM is refused on cleartext too");
    sc.close();
});

t.test("greeting: BYE, PREAUTH, non-greeting, STARTTLS required but absent", async (a) => {
    const f = fakeImap({ greeting: "* BYE [UNAVAILABLE] go away" });
    const e = await a.rejects(new ImapClient(base(f)).connect(), { code: "IMAP_CONNECTION" });
    a.match(e && e.message, /go away/);
    f.close();
    const g = fakeImap({ greeting: "* PREAUTH [CAPABILITY IMAP4rev2] welcome back" });
    const d = new ImapClient(base(g, { user: undefined, pass: undefined }));
    await d.connect();
    a.ok(!g.st.cmds.some((x) => /AUTHENTICATE|LOGIN/.test(x)), "PREAUTH skips auth");
    await d.close();
    g.close();
    const h = fakeImap({ greeting: "* PREAUTH [CAPABILITY IMAP4rev2 STARTTLS] hi" });
    await a.rejects(new ImapClient(base(h, { tls: "starttls" })).connect(), { code: "IMAP_TLS" });
    h.close();
    const k = fakeImap({ greeting: "A001 OK nope" });
    await a.rejects(new ImapClient(base(k)).connect(), { code: "IMAP_PROTOCOL" });
    k.close();
    const m = fakeImap({ caps: "IMAP4rev1 AUTH=PLAIN" });
    await a.rejects(new ImapClient(base(m, { tls: "starttls" })).connect(), { code: "IMAP_TLS" });
    m.close();
});

t.test("STARTTLS injection: bytes after the tagged OK abort before any TLS (RFC 9051 11.1)", async (a) => {
    const f = fakeImap({ caps: "IMAP4rev2 STARTTLS LOGINDISABLED", on(cmd) { if (cmd.verb === "STARTTLS") return "$T OK begin\r\n* OK [CAPABILITY IMAP4rev2 AUTH=PLAIN] injected"; } });
    await a.rejects(new ImapClient(base(f, { tls: "starttls" })).connect(), { code: "IMAP_TLS" });
    a.ok(!f.st.writes.some((w) => w.charCodeAt(0) === 0x16), "no TLS ClientHello after the injection");
    f.close();
    const g = fakeImap({ caps: "IMAP4rev2 STARTTLS", on(cmd) { if (cmd.verb === "STARTTLS") return "$T NO not now"; } });
    await a.rejects(new ImapClient(base(g, { tls: "starttls" })).connect(), { code: "IMAP_TLS" });
    g.close();
});

t.test("late STARTTLS injection: plaintext arriving after the tagged OK in its own segment", async (a) => {
    const f = fakeImap({ caps: "IMAP4rev2 STARTTLS LOGINDISABLED", on(cmd, x) { if (cmd.verb === "STARTTLS") { x.send(cmd.tag + " OK begin\r\n"); setTimeout(() => x.send("* OK [CAPABILITY IMAP4rev2 AUTH=PLAIN] late\r\n"), 5); return null; } } });
    await a.rejects(new ImapClient(base(f, { tls: "starttls" })).connect(), { code: "IMAP_TLS" });
    a.ok(!f.st.cmds.some((x) => /AUTHENTICATE|LOGIN/.test(x)), "no credentials after a late injection");
    f.close();
});

t.test("STARTTLS through a plaintext->TLS relay: capabilities re-fetched over TLS, then AUTH", async (a) => {
    if (!cert) a.skip("openssl could not make a test certificate");
    const inner = fakeImap({ greeting: null, caps: "IMAP4rev2 AUTH=PLAIN", tls: { cert: cert.cert, key: cert.key } });
    const outer = fakeImap({
        caps: "IMAP4rev2 STARTTLS LOGINDISABLED",
        on(cmd, x) {
            if (cmd.verb === "NOOP") outer.st.plainNoop = true;
            if (cmd.verb !== "STARTTLS") return undefined;
            const q = [];
            let up = null;
            x.pipe = (b) => { outer.st.writes.push(latin1(b)); if (up) up.write(b); else q.push(b.slice()); };
            TCPServer.connect({ host: "127.0.0.1", port: inner.port }, {
                connect(u) { up = u; for (const b of q) u.write(b); },
                data(u, b) { try { x.c.write(b); } catch (e) {} },
                close() { try { x.c.close(); } catch (e) {} },
            });
            return "$T OK Begin TLS negotiation now";
        },
    });
    const c = new ImapClient(base(outer, { tls: "starttls", insecureAuth: false, ca: cert.ca, servername: "localhost" }));
    const cp = c.connect(), np = c.noop();
    await cp;
    await np;
    a.ok(!outer.st.plainNoop, "a NOOP issued during connect never goes out in cleartext");
    const iA = inner.st.cmds.findIndex((x) => / AUTHENTICATE /.test(x)), iN = inner.st.cmds.findIndex((x) => / NOOP$/.test(x));
    a.ok(iA >= 0 && iN > iA, "the early NOOP goes out only after AUTH: " + JSON.stringify(inner.st.cmds));
    a.ok(outer.st.writes.some((w) => w.charCodeAt(0) === 0x16), "TLS records went through the relay");
    a.ok(inner.st.cmds.some((x) => / CAPABILITY$/.test(x)), "CAPABILITY re-issued over TLS");
    a.eq(inner.st.mech, "PLAIN", "AUTH happened inside TLS");
    a.ok(!c.capabilities.has("STARTTLS"), "pre-TLS capabilities discarded");
    await c.noop();
    await c.close();
    outer.close();
    inner.close();
});

t.test("implicit TLS (993 semantics) with a pinned CA; wrong servername fails IMAP_TLS", async (a) => {
    if (!cert) a.skip("openssl could not make a test certificate");
    const f = fakeImap({ caps: "IMAP4rev2 AUTH=PLAIN", tls: { cert: cert.cert, key: cert.key } });
    const c = new ImapClient(base(f, { tls: "implicit", insecureAuth: false, ca: cert.ca, servername: "localhost" }));
    await c.connect();
    a.eq(f.st.mech, "PLAIN");
    await c.close();
    const d = new ImapClient(base(f, { tls: "implicit", ca: cert.ca, servername: "wrong.example" }));
    await a.rejects(d.connect(), { code: "IMAP_TLS" });
    f.close();
});

await t.run();

// covers: contract dyna:smtp.* -- spec for SmtpClient and SmtpServer options, TLS, SASL, BDAT, DSN, streaming
import { describeModule, verify } from "dyna:test";
import { SmtpClient, SmtpServer } from "dyna:smtp";
import { pbkdf2, hmac, sha1, sha256, sha512 } from "dyna:crypto";
import * as file from "dyna:file";
import { testCert } from "../lib/services.js";

const m = describeModule("dyna:smtp");
const enc = new TextEncoder();
const dec = new TextDecoder();

const SAMPLE_MSG =
    "From: sender@example.test\r\n" +
    "To: rcpt@example.test\r\n" +
    "Subject: SMTP Spec\r\n" +
    "\r\n" +
    "Hello world\r\n" +
    ".leading dot\r\n" +
    "..double dot\r\n" +
    "End\r\n";

let tmpDir = null;
let cert = null;

m.beforeAll(() => {
    tmpDir = file.makeTempDir("smtp_fn_spec_");
    cert = testCert({ dir: String(tmpDir) });
});

m.afterAll(() => {
    if (tmpDir) {
        try {
            file.removeAll(tmpDir);
        } catch {}
    }
});

async function makeScramCreds(mech, pass, iterations = 4096) {
    const hashMap = { "SCRAM-SHA-1": "sha1", "SCRAM-SHA-256": "sha256", "SCRAM-SHA-512": "sha512" };
    const lenMap = { sha1: 20, sha256: 32, sha512: 64 };
    const fnMap = { sha1: sha1, sha256: sha256, sha512: sha512 };
    const h = hashMap[mech];
    const salt = enc.encode("spec-salt-" + mech);
    const sp = await pbkdf2({ hash: h, password: pass, salt, iterations, length: lenMap[h] });
    const storedKey = fnMap[h](hmac(h, sp, "Client Key"));
    const serverKey = hmac(h, sp, "Server Key");
    return { salt, iterations, storedKey, serverKey };
}

function startServer(opts = {}) {
    const srv = new SmtpServer({ host: "127.0.0.1", port: 0, tls: "none", name: "mx.spec.test", ...opts });
    srv.listen();
    return srv;
}

m.cls("SmtpClient", (c) => {
    c.fn("constructor", (t) => {
        t.it("validates SmtpOptions, rejects bad inputs, hostile args, and preserves prototypes", (a) => {
            verify.rejectsAll(
                a,
                (arg) => new SmtpClient(arg),
                [
                    null,
                    undefined,
                    {},
                    { host: 123 },
                    { host: "127.0.0.1", unknownKey: 1 },
                    { host: "127.0.0.1", port: 0 },
                    { host: "127.0.0.1", port: 70000 },
                    { host: "127.0.0.1", tls: "bogus" },
                    { host: "127.0.0.1", maxConnections: 0 },
                    { host: "127.0.0.1", maxConnections: 65 },
                    { host: "127.0.0.1", connectTimeoutMs: 0 },
                    { host: "127.0.0.1", commandTimeoutMs: 0 },
                    { host: "127.0.0.1", idleTimeoutMs: -1 },
                    { host: "127.0.0.1", scramMaxIterations: 100 },
                    { host: "127.0.0.1", mechanisms: ["NO_SUCH_MECH"] },
                ],
            );
            verify.hostileArgs(a, (arg) => new SmtpClient(arg));
            verify.prototypeIntegrity(a, () => {
                const cl = new SmtpClient({
                    host: "127.0.0.1",
                    port: 2525,
                    tls: "none",
                    name: "client.test",
                    connectTimeoutMs: 2000,
                    commandTimeoutMs: 5000,
                    idleTimeoutMs: 500,
                    maxConnections: 2,
                    maxMessagesPerConnection: 5,
                    scramMaxIterations: 8192,
                });
                cl.close();
            });
        });

        t.it("rejects re-entrant close inside option getter", (a) => {
            const cl = new SmtpClient({ host: "127.0.0.1", port: 2525, tls: "none" });
            try {
                const hostileMsg = {
                    get from() {
                        cl.close();
                        return "a@b.test";
                    },
                    to: "c@d.test",
                    data: "Subject: x\r\n\r\nhi\r\n",
                };
                a.expect(() => cl.send(hostileMsg)).toThrow(TypeError);
            } finally {
                cl.close();
            }
        });
    });

    c.fn("send", (t) => {
        t.it("delivers messages with transparency, null reverse-path, partial recipient reject, and Uint8Array body", async (a) => {
            const received = [];
            const srv = startServer({
                onRcpt(_sess, rcpt) {
                    if (rcpt.address === "deny@example.test") {
                        return { code: 550, message: "No such user", enhanced: "5.1.1" };
                    }
                    return true;
                },
                onData(_sess, msg) {
                    received.push({ from: msg.from, to: msg.to.map((x) => x.address), body: dec.decode(msg.data) });
                },
            });
            const cl = new SmtpClient({ host: "127.0.0.1", port: srv.port, tls: "none", name: "cli.spec.test" });
            try {
                const r1 = await cl.send({
                    from: "sender@example.test",
                    to: ["ok@example.test", "deny@example.test"],
                    data: SAMPLE_MSG,
                });
                a.expect(r1.code).toBe(250);
                a.expect(r1.accepted).toEqual(["ok@example.test"]);
                a.expect(r1.rejected).toHaveLength(1);
                a.expect(r1.rejected[0].recipient).toBe("deny@example.test");
                a.expect(r1.rejected[0].code).toBe(550);
                a.expect(r1.rejected[0].enhanced).toBe("5.1.1");
                a.expect(received[0].body).toBe(SAMPLE_MSG);

                const r2 = await cl.send({
                    from: "",
                    to: "bounce@example.test",
                    data: enc.encode("Subject: DSN\r\n\r\nBody\r\n"),
                });
                a.expect(r2.accepted).toEqual(["bounce@example.test"]);
                a.expect(received[1].from).toBe("");

                await cl.quit();
            } finally {
                cl.close();
                srv.close();
            }
        });

        t.it("supports BDAT/CHUNKING and BINARYMIME with NUL and 8-bit octets", async (a) => {
            let captured = null;
            const srv = startServer({
                onData(_sess, msg) {
                    captured = msg;
                },
            });
            const cl = new SmtpClient({ host: "127.0.0.1", port: srv.port, tls: "none" });
            try {
                const binaryPayload = new Uint8Array([0x53, 0x75, 0x62, 0x3a, 0x20, 0x00, 0xff, 0x0a, 0x0d, 0x41]);
                const r = await cl.send({
                    from: "bin@example.test",
                    to: "dst@example.test",
                    data: binaryPayload,
                    bdat: true,
                });
                a.expect(r.code).toBe(250);
                a.expect(captured.body).toBe("BINARYMIME");
                a.expect(captured.size).toBe(binaryPayload.length);
                a.expect(Array.from(captured.data)).toEqual(Array.from(binaryPayload));
                await cl.quit();
            } finally {
                cl.close();
                srv.close();
            }
        });

        t.it("sends RFC 3461 DSN parameters and rejects SMTP_LOCAL when server disables DSN", async (a) => {
            let gotMail = null;
            let gotRcpt = null;
            const srvWithDsn = startServer({
                onMail(_sess, mail) {
                    gotMail = mail;
                },
                onRcpt(_sess, rcpt) {
                    gotRcpt = rcpt;
                },
            });
            const srvNoDsn = startServer({ disable: ["DSN"] });
            const cl1 = new SmtpClient({ host: "127.0.0.1", port: srvWithDsn.port, tls: "none" });
            const cl2 = new SmtpClient({ host: "127.0.0.1", port: srvNoDsn.port, tls: "none" });
            try {
                const r = await cl1.send({
                    from: "a@example.test",
                    to: "b@example.test",
                    data: "Subject: dsn\r\n\r\nhi\r\n",
                    dsn: { ret: "HDRS", envid: "env+1=2", notify: ["SUCCESS", "FAILURE"], orcpt: true },
                });
                a.expect(r.code).toBe(250);
                a.expect(gotMail.ret).toBe("HDRS");
                a.expect(gotMail.envid).toBe("env+2B1+3D2");
                a.expect(gotRcpt.notify).toBe("SUCCESS,FAILURE");
                a.expect(gotRcpt.orcpt).toBe("rfc822;b@example.test");

                let err = null;
                try {
                    await cl2.send({
                        from: "a@example.test",
                        to: "b@example.test",
                        data: "Subject: dsn\r\n\r\nhi\r\n",
                        dsn: { ret: "FULL" },
                    });
                } catch (e) {
                    err = e;
                }
                a.expect(err).not.toBeNull();
                a.expect(err.code).toBe("SMTP_LOCAL");
            } finally {
                cl1.close();
                cl2.close();
                srvWithDsn.close();
                srvNoDsn.close();
            }
        });

        t.it("supports STARTTLS, opportunistic fallback, implicit TLS, and rejects bad TLS", async (a) => {
            if (!cert) {
                a.skip("openssl test certificate unavailable");
                return;
            }
            const srvStarttls = startServer({ tls: "starttls", cert: cert.cert, key: cert.key, requireTls: true });
            const srvImplicit = startServer({ tls: "implicit", cert: cert.cert, key: cert.key });
            const srvPlain = startServer({ tls: "none" });

            const clStarttls = new SmtpClient({
                host: "127.0.0.1",
                port: srvStarttls.port,
                tls: "starttls",
                ca: cert.ca,
                servername: "localhost",
            });
            const clImplicit = new SmtpClient({
                host: "127.0.0.1",
                port: srvImplicit.port,
                tls: "implicit",
                ca: cert.ca,
                servername: "localhost",
            });
            const clOpp = new SmtpClient({
                host: "127.0.0.1",
                port: srvPlain.port,
                tls: "opportunistic",
            });
            const clReqFail = new SmtpClient({
                host: "127.0.0.1",
                port: srvPlain.port,
                tls: "starttls",
            });
            const clBadName = new SmtpClient({
                host: "127.0.0.1",
                port: srvImplicit.port,
                tls: "implicit",
                ca: cert.ca,
                servername: "wrong.example",
            });

            try {
                const r1 = await clStarttls.send({ from: "a@b.test", to: "c@d.test", data: "Subject: s\r\n\r\nok\r\n" });
                a.expect(r1.code).toBe(250);
                const r2 = await clImplicit.send({ from: "a@b.test", to: "c@d.test", data: "Subject: i\r\n\r\nok\r\n" });
                a.expect(r2.code).toBe(250);
                const r3 = await clOpp.send({ from: "a@b.test", to: "c@d.test", data: "Subject: o\r\n\r\nok\r\n" });
                a.expect(r3.code).toBe(250);

                let e1 = null;
                try {
                    await clReqFail.send({ from: "a@b.test", to: "c@d.test", data: "Subject: x\r\n\r\nno\r\n" });
                } catch (e) {
                    e1 = e;
                }
                a.expect(e1).not.toBeNull();
                a.expect(e1.code).toBe("SMTP_TLS");

                let e2 = null;
                try {
                    await clBadName.send({ from: "a@b.test", to: "c@d.test", data: "Subject: x\r\n\r\nno\r\n" });
                } catch (e) {
                    e2 = e;
                }
                a.expect(e2).not.toBeNull();
                a.expect(e2.code).toBe("SMTP_TLS");
            } finally {
                clStarttls.close();
                clImplicit.close();
                clOpp.close();
                clReqFail.close();
                clBadName.close();
                srvStarttls.close();
                srvImplicit.close();
                srvPlain.close();
            }
        });

        t.it("authenticates with SCRAM-SHA-256, PLAIN, LOGIN, OAUTHBEARER, XOAUTH2 and enforces insecureAuth", async (a) => {
            const scramCreds = await makeScramCreds("SCRAM-SHA-256", "s3cr3t");
            const authedUsers = [];
            const srv = startServer({
                insecureAuth: true,
                requireAuth: true,
                mechanisms: ["SCRAM-SHA-256", "PLAIN", "LOGIN", "OAUTHBEARER", "XOAUTH2"],
                onAuth(_sess, auth) {
                    authedUsers.push(auth.mechanism + ":" + auth.username + ":" + (auth.authzid || ""));
                    if (auth.mechanism === "SCRAM-SHA-256") {
                        return auth.username === "alice" ? scramCreds : false;
                    }
                    if (auth.mechanism === "PLAIN" || auth.mechanism === "LOGIN") {
                        return auth.username === "alice" && auth.password === "s3cr3t";
                    }
                    if (auth.mechanism === "OAUTHBEARER" || auth.mechanism === "XOAUTH2") {
                        return auth.username === "alice" && auth.token === "tok-123";
                    }
                    return false;
                },
            });

            const clients = [];
            try {
                const makeCl = (extra) => {
                    const cl = new SmtpClient({ host: "127.0.0.1", port: srv.port, tls: "none", ...extra });
                    clients.push(cl);
                    return cl;
                };

                const cNoInsecure = makeCl({ user: "alice", pass: "s3cr3t", mechanisms: ["PLAIN"], insecureAuth: false });
                let errAuth = null;
                try {
                    await cNoInsecure.send({ from: "a@b.test", to: "c@d.test", data: "Subject: x\r\n\r\n1\r\n" });
                } catch (e) {
                    errAuth = e;
                }
                a.expect(errAuth).not.toBeNull();
                a.expect(errAuth.code).toBe("SMTP_AUTH");

                for (const cfg of [
                    { user: "alice", pass: "s3cr3t", authzid: "admin", mechanisms: ["SCRAM-SHA-256"], insecureAuth: true },
                    { user: "alice", pass: "s3cr3t", mechanisms: ["PLAIN"], insecureAuth: true },
                    { user: "alice", pass: "s3cr3t", mechanisms: ["LOGIN"], insecureAuth: true },
                    { user: "alice", token: "tok-123", mechanisms: ["OAUTHBEARER"], insecureAuth: true },
                    { user: "alice", token: "tok-123", mechanisms: ["XOAUTH2"], insecureAuth: true },
                ]) {
                    const cl = makeCl(cfg);
                    const res = await cl.send({ from: "a@b.test", to: "c@d.test", data: "Subject: ok\r\n\r\n1\r\n" });
                    a.expect(res.code).toBe(250);
                }

                a.expect(authedUsers).toEqual([
                    "SCRAM-SHA-256:alice:admin",
                    "PLAIN:alice:",
                    "LOGIN:alice:",
                    "OAUTHBEARER:alice:",
                    "XOAUTH2:alice:",
                ]);
            } finally {
                for (const cl of clients) {
                    cl.close();
                }
                srv.close();
            }
        });

        t.it("validates bad send arguments and handles connection pool and maxMessagesPerConnection", async (a) => {
            let count = 0;
            const srv = startServer({
                onData() {
                    count++;
                },
            });
            const cl = new SmtpClient({
                host: "127.0.0.1",
                port: srv.port,
                tls: "none",
                maxConnections: 2,
                maxMessagesPerConnection: 2,
            });
            try {
                verify.rejectsAll(
                    a,
                    (msg) => cl.send(msg),
                    [
                        null,
                        undefined,
                        {},
                        { from: "a@b.test", to: [], data: "x" },
                        { from: "a@b.test", to: "c@d.test", data: "x", extraKey: 1 },
                        { from: "a@b.test", to: "c@d.test", data: 123 },
                    ],
                );

                const sends = [];
                for (let i = 0; i < 4; i++) {
                    sends.push(cl.send({ from: "a@b.test", to: "c@d.test", data: "Subject: p\r\n\r\n" + i + "\r\n" }));
                }
                const results = await Promise.all(sends);
                a.expect(results).toHaveLength(4);
                a.expect(count).toBe(4);
                await cl.quit();
            } finally {
                cl.close();
                srv.close();
            }
        });
    });

    c.fn("stats", (t) => {
        t.it("reports message, job, connection, queue, and latency percentile counters", async (a) => {
            const srv = startServer();
            const cl = new SmtpClient({ host: "127.0.0.1", port: srv.port, tls: "none" });
            try {
                await cl.send({ from: "a@b.test", to: "c@d.test", data: "Subject: s\r\n\r\nbody\r\n" });
                const st = cl.stats();
                a.expect(st.messages).toBeGreaterThanOrEqual(1);
                a.expect(st.jobs).toBeGreaterThanOrEqual(1);
                a.expect(st.connections).toBeGreaterThanOrEqual(0);
                a.expect(st.queued).toBe(0);
                a.expect(st.handoffP50Us).toBeTypeOf("number");
                a.expect(st.handoffP99Us).toBeTypeOf("number");
                a.expect(st.mainP50Us).toBeTypeOf("number");
                a.expect(st.mainP99Us).toBeTypeOf("number");
                await cl.quit();
            } finally {
                cl.close();
                srv.close();
            }
        });
    });

    c.fn("quit", (t) => {
        t.it("drains queue, closes cleanly, and rejects subsequent send", async (a) => {
            const srv = startServer();
            const cl = new SmtpClient({ host: "127.0.0.1", port: srv.port, tls: "none" });
            try {
                await cl.send({ from: "a@b.test", to: "c@d.test", data: "Subject: q\r\n\r\n1\r\n" });
                await cl.quit();
                a.expect(() => cl.send({ from: "a@b.test", to: "c@d.test", data: "Subject: q\r\n\r\n2\r\n" })).toThrow();
                cl.close();
                a.expect(cl.closed).toBe(true);
            } finally {
                cl.close();
                srv.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, and closed property", (a) => {
            let ref = null;
            {
                using cl = new SmtpClient({ host: "127.0.0.1", port: 2525, tls: "none" });
                ref = cl;
                a.expect(cl.closed).toBe(false);
                a.expect(cl[Symbol.dispose]).toBeTypeOf("function");
            }
            a.expect(ref.closed).toBe(true);
            ref.close();
            ref.dispose();
            a.expect(ref.closed).toBe(true);
        });
    });
});

m.cls("SmtpServer", (c) => {
    c.fn("constructor", (t) => {
        t.it("validates SmtpServerOptions, hostile args, and preserves prototypes", (a) => {
            verify.rejectsAll(
                a,
                (arg) => new SmtpServer(arg),
                [
                    null,
                    { unknownOption: true },
                    { tls: "starttls" },
                    { requireAuth: true },
                    { onAbort() {} },
                    { mechanisms: ["CRAM-MD5"] },
                    { disable: ["UNKNOWN_EXT"] },
                    { maxMessageSize: 0 },
                    { maxRecipients: 0 },
                    { maxErrors: 0 },
                    { maxMessagesPerSession: 0 },
                    { maxAuthFailures: 0 },
                    { maxConnections: 0 },
                    { commandTimeoutMs: 0 },
                    { dataTimeoutMs: 0 },
                    { chunkSize: 100 },
                ],
            );
            verify.hostileArgs(a, (arg) => new SmtpServer(arg));
            verify.prototypeIntegrity(a, () => {
                const s = new SmtpServer({ host: "127.0.0.1", port: 0, tls: "none" });
                s.close();
            });
        });
    });

    c.fn("listen", (t) => {
        t.it("binds ephemeral port, updates .port, and throws TypeError on second listen()", (a) => {
            const srv = new SmtpServer({ host: "127.0.0.1", port: 0, tls: "none" });
            try {
                const port = srv.listen();
                a.expect(port).toBeGreaterThan(0);
                a.expect(srv.port).toBe(port);
                a.expect(() => srv.listen()).toThrow(TypeError);
            } finally {
                srv.close();
            }
        });
    });

    c.fn("hooks", (t) => {
        t.it("invokes onHelo, onMail, onRcpt, onChunk, onData with full session metadata", async (a) => {
            const chunks = [];
            let heloInfo = null;
            let sessSnap = null;
            let dataMeta = null;
            const srv = startServer({
                chunkSize: 1024,
                onHelo(sess, h) {
                    heloInfo = h;
                    sessSnap = { id: sess.id, addr: sess.remoteAddress, port: sess.remotePort, tls: sess.tls };
                },
                onChunk(_sess, chunk) {
                    chunks.push(chunk);
                },
                onData(_sess, msg) {
                    dataMeta = { from: msg.from, size: msg.size, hasData: msg.data !== undefined };
                },
            });
            const cl = new SmtpClient({ host: "127.0.0.1", port: srv.port, tls: "none", name: "helo.spec.test" });
            try {
                const body = "Subject: chunk\r\n\r\n" + ("A".repeat(80) + "\r\n").repeat(30);
                const r = await cl.send({ from: "s@b.test", to: "r@b.test", data: body });
                a.expect(r.code).toBe(250);
                a.expect(heloInfo).toEqual({ name: "helo.spec.test", ehlo: true });
                a.expect(sessSnap.addr).toBe("127.0.0.1");
                a.expect(sessSnap.port).toBeGreaterThan(0);
                a.expect(sessSnap.tls).toBe(false);
                a.expect(chunks.length).toBeGreaterThanOrEqual(2);
                for (const ch of chunks) {
                    a.expect(ch.byteLength).toBeLessThanOrEqual(1024);
                }
                const total = chunks.reduce((n, ch) => n + ch.byteLength, 0);
                a.expect(total).toBe(body.length);
                a.expect(dataMeta).toEqual({ from: "s@b.test", size: body.length, hasData: false });
                await cl.quit();
            } finally {
                cl.close();
                srv.close();
            }
        });

        t.it("invokes onAbort and increments hookErrors when onChunk throws", async (a) => {
            let abortedCode = null;
            let dataCalled = false;
            const srv = startServer({
                onChunk() {
                    throw new Error("chunk boom");
                },
                onAbort(_sess, code) {
                    abortedCode = code;
                },
                onData() {
                    dataCalled = true;
                },
            });
            const cl = new SmtpClient({ host: "127.0.0.1", port: srv.port, tls: "none" });
            try {
                let err = null;
                try {
                    await cl.send({ from: "s@b.test", to: "r@b.test", data: "Subject: x\r\n\r\nboom\r\n" });
                } catch (e) {
                    err = e;
                }
                a.expect(err).not.toBeNull();
                a.expect(err.code).toBe("SMTP_REJECTED");
                a.expect(err.smtpCode).toBe(451);
                a.expect(abortedCode).toBe(451);
                a.expect(dataCalled).toBe(false);
                a.expect(srv.stats().hookErrors).toBeGreaterThanOrEqual(1);
            } finally {
                cl.close();
                srv.close();
            }
        });
    });

    c.fn("stats", (t) => {
        t.it("reports server connection, session, message, job, refused, and latency counters", async (a) => {
            const srv = startServer({ onData() {} });
            const cl = new SmtpClient({ host: "127.0.0.1", port: srv.port, tls: "none" });
            try {
                await cl.send({ from: "a@b.test", to: "c@d.test", data: "Subject: st\r\n\r\nok\r\n" });
                const mid = srv.stats();
                a.expect(mid.connections).toBeGreaterThanOrEqual(1);
                await cl.quit();
                const st = srv.stats();
                a.expect(st.sessions).toBeGreaterThanOrEqual(1);
                a.expect(st.messages).toBe(1);
                a.expect(st.jobs).toBeGreaterThanOrEqual(1);
                a.expect(st.refused).toBe(0);
                a.expect(st.hookErrors).toBe(0);
                a.expect(st.handoffP50Us).toBeTypeOf("number");
                a.expect(st.handoffP99Us).toBeTypeOf("number");
                a.expect(st.mainP50Us).toBeTypeOf("number");
                a.expect(st.mainP99Us).toBeTypeOf("number");
            } finally {
                cl.close();
                srv.close();
            }
        });

        t.it("increments stats().messages without an onData hook", async (a) => {
            const srv = startServer();
            const cl = new SmtpClient({ host: "127.0.0.1", port: srv.port, tls: "none" });
            try {
                await cl.send({ from: "a@b.test", to: "c@d.test", data: "Subject: m1\r\n\r\none\r\n" });
                await cl.send({ from: "a@b.test", to: "c@d.test", data: "Subject: m2\r\n\r\ntwo\r\n" });
                await cl.quit();
                a.expect(srv.stats().messages).toBe(2);
            } finally {
                cl.close();
                srv.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, and closed property", (a) => {
            let ref = null;
            {
                using srv = new SmtpServer({ host: "127.0.0.1", port: 0, tls: "none" });
                ref = srv;
                srv.listen();
                a.expect(srv.closed).toBe(false);
                a.expect(srv[Symbol.dispose]).toBeTypeOf("function");
            }
            a.expect(ref.closed).toBe(true);
            ref.close();
            ref.dispose();
            a.expect(ref.closed).toBe(true);
        });
    });
});

await m.run();

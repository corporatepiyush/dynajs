// covers: contract dyna:pop3.* -- spec for Pop3Client options, TLS, SASL/APOP/USER, pipelining, retrStream, LANG
import { describeModule, verify } from "dyna:test";
import { Pop3Client } from "dyna:pop3";
import * as file from "dyna:file";
import { fakePop3, CAPS, dec } from "./pop3_fake.js";
import { testCert } from "../lib/services.js";

const m = describeModule("dyna:pop3");

let tmpDir = null;
let cert = null;

m.beforeAll(() => {
    tmpDir = file.makeTempDir("pop3_fn_spec_");
    cert = testCert({ dir: String(tmpDir) });
});

m.afterAll(() => {
    if (tmpDir) {
        try {
            file.removeAll(tmpDir);
        } catch {}
    }
});

function baseOpts(srv, extra = {}) {
    return {
        host: "127.0.0.1",
        port: srv.port,
        tls: "none",
        user: "user",
        pass: "pencil",
        insecureAuth: true,
        connectTimeoutMs: 4000,
        commandTimeoutMs: 4000,
        ...extra,
    };
}

const DOT_MSG = "Subject: Dot test\r\n\r\nline1\r\n.dotline\r\n..twodots\r\nline4\r\n";
const SECOND_MSG = "Subject: Second\r\n\r\nhello second\r\n";

m.cls("Pop3Client", (c) => {
    c.fn("constructor", (t) => {
        t.it("validates Pop3Options, limits, dyna, hostile args, and preserves prototypes", (a) => {
            verify.rejectsAll(
                a,
                (arg) => new Pop3Client(arg),
                [
                    null,
                    undefined,
                    {},
                    { host: "127.0.0.1" },
                    { host: "127.0.0.1", user: "u" },
                    { host: 123, user: "u", pass: "p" },
                    { host: "127.0.0.1", user: "u", pass: "p", unknownKey: 1 },
                    { host: "127.0.0.1", user: "u", pass: "p", port: 0 },
                    { host: "127.0.0.1", user: "u", pass: "p", port: 70000 },
                    { host: "127.0.0.1", user: "u", pass: "p", tls: "bogus" },
                    { host: "127.0.0.1", user: "u", pass: "p", mechanisms: [] },
                    { host: "127.0.0.1", user: "u", pass: "p", mechanisms: ["NO_SUCH"] },
                    { host: "127.0.0.1", user: "u", pass: "p", connectTimeoutMs: 0 },
                    { host: "127.0.0.1", user: "u", pass: "p", commandTimeoutMs: 0 },
                    { host: "127.0.0.1", user: "u", pass: "p", scramMaxIterations: 100 },
                    { host: "127.0.0.1", user: "u", pass: "p", limits: { lineBytes: 100 } },
                    { host: "127.0.0.1", user: "u", pass: "p", limits: { messageBytes: 100 } },
                    { host: "127.0.0.1", user: "u", pass: "p", limits: { unknownLimit: 1 } },
                    { host: "127.0.0.1", user: "u", pass: "p", dyna: { unknownMeta: true } },
                    { host: "127.0.0.1", user: "u", pass: "p", meta: { pipelining: true } },
                    { host: "bad\r\nhost", user: "u", pass: "p" },
                ],
            );
            verify.hostileArgs(a, (arg) => new Pop3Client(arg));
            verify.prototypeIntegrity(a, () => {
                const cl = new Pop3Client({
                    host: "127.0.0.1",
                    port: 110,
                    tls: "none",
                    user: "u",
                    pass: "p",
                    insecureAuth: true,
                    limits: { lineBytes: 4096, messageBytes: 1048576 },
                    dyna: { pipelining: true, utf8: true },
                });
                cl.dispose();
            });
        });
    });

    c.fn("connect", (t) => {
        t.it("connects idempotently, populates capabilities, and rejects commands before connect", async (a) => {
            const srv = fakePop3({ msgs: [DOT_MSG, SECOND_MSG] });
            const cl = new Pop3Client(baseOpts(srv));
            try {
                a.expect(cl.capabilities).toBeNull();
                let preErr = null;
                try {
                    await cl.stat();
                } catch (e) {
                    preErr = e;
                }
                a.expect(preErr).not.toBeNull();
                a.expect(preErr.code).toBe("POP3_CLOSED");

                await cl.connect();
                await cl.connect();
                a.expect(cl.capabilities).not.toBeNull();
                a.expect(cl.capabilities.TOP).toEqual([]);
                a.expect(cl.capabilities.UIDL).toEqual([]);
                a.expect(cl.capabilities.PIPELINING).toEqual([]);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });

        t.it("authenticates via SCRAM-SHA-256, PLAIN, LOGIN, USER, APOP, OAUTHBEARER, and enforces TLS/insecureAuth", async (a) => {
            const capsAll = [...CAPS, "SASL PLAIN LOGIN SCRAM-SHA-256 OAUTHBEARER", "UTF8 USER"];
            const srv = fakePop3({ caps: capsAll, msgs: [DOT_MSG] });
            const clients = [];
            const makeCl = (extra) => {
                const cl = new Pop3Client(baseOpts(srv, extra));
                clients.push(cl);
                return cl;
            };

            try {
                const cNoInsecure = makeCl({ insecureAuth: false });
                let eAuth = null;
                try {
                    await cNoInsecure.connect();
                } catch (e) {
                    eAuth = e;
                }
                a.expect(eAuth).not.toBeNull();
                a.expect(eAuth.code).toBe("POP3_AUTH");

                const cNoStls = new Pop3Client({
                    host: "127.0.0.1",
                    port: srv.port,
                    tls: "starttls",
                    user: "user",
                    pass: "pencil",
                });
                clients.push(cNoStls);
                let eTls = null;
                try {
                    await cNoStls.connect();
                } catch (e) {
                    eTls = e;
                }
                a.expect(eTls).not.toBeNull();
                a.expect(eTls.code).toBe("POP3_TLS");

                for (const cfg of [
                    { mechanisms: ["SCRAM-SHA-256"] },
                    { mechanisms: ["PLAIN"] },
                    { mechanisms: ["LOGIN"] },
                    { mechanisms: ["USER"] },
                    { mechanisms: ["APOP"] },
                    { pass: undefined, token: "tok-pop3", mechanisms: ["OAUTHBEARER"] },
                ]) {
                    const cl = makeCl(cfg);
                    await cl.connect();
                    const st = await cl.stat();
                    a.expect(st.count).toBe(1);
                    await cl.close();
                }

                if (cert) {
                    const srvTls = fakePop3({ tls: { cert: cert.cert, key: cert.key }, msgs: [DOT_MSG] });
                    const clTls = new Pop3Client({
                        host: "127.0.0.1",
                        port: srvTls.port,
                        tls: "implicit",
                        ca: cert.ca,
                        servername: "localhost",
                        user: "user",
                        pass: "pencil",
                    });
                    const clWrongHost = new Pop3Client({
                        host: "127.0.0.1",
                        port: srvTls.port,
                        tls: "implicit",
                        ca: cert.ca,
                        servername: "wrong.example",
                        user: "user",
                        pass: "pencil",
                    });
                    try {
                        await clTls.connect();
                        a.expect((await clTls.stat()).count).toBe(1);
                        await clTls.close();

                        let eHost = null;
                        try {
                            await clWrongHost.connect();
                        } catch (e) {
                            eHost = e;
                        }
                        a.expect(eHost).not.toBeNull();
                        a.expect(eHost.code).toBe("POP3_TLS");
                    } finally {
                        clTls.dispose();
                        clWrongHost.dispose();
                        srvTls.close();
                    }
                }
            } finally {
                for (const cl of clients) {
                    cl.dispose();
                }
                srv.close();
            }
        });
    });

    c.fn("stat", (t) => {
        t.it("returns message count and total octet size", async (a) => {
            const srv = fakePop3({ msgs: [DOT_MSG, SECOND_MSG] });
            const cl = new Pop3Client(baseOpts(srv));
            try {
                await cl.connect();
                const st = await cl.stat();
                a.expect(st.count).toBe(2);
                a.expect(st.size).toBe(DOT_MSG.length + SECOND_MSG.length);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("list", (t) => {
        t.it("lists all messages or a single message and validates msg argument", async (a) => {
            const srv = fakePop3({ msgs: [DOT_MSG, SECOND_MSG] });
            const cl = new Pop3Client(baseOpts(srv));
            try {
                await cl.connect();
                const all = await cl.list();
                a.expect(all).toEqual([
                    { msg: 1, size: DOT_MSG.length },
                    { msg: 2, size: SECOND_MSG.length },
                ]);
                const one = await cl.list(2);
                a.expect(one).toEqual({ msg: 2, size: SECOND_MSG.length });

                verify.rejectsAll(a, (arg) => cl.list(arg), [0, -1, 1.5, "1", null]);

                let err = null;
                try {
                    await cl.list(99);
                } catch (e) {
                    err = e;
                }
                a.expect(err).not.toBeNull();
                a.expect(err.code).toBe("POP3_ERR");
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("uidl", (t) => {
        t.it("returns unique ids for all messages or a single message", async (a) => {
            const srv = fakePop3({ msgs: [DOT_MSG, SECOND_MSG], uids: ["u-alpha", "u-beta"] });
            const cl = new Pop3Client(baseOpts(srv));
            try {
                await cl.connect();
                a.expect(await cl.uidl()).toEqual([
                    { msg: 1, uid: "u-alpha" },
                    { msg: 2, uid: "u-beta" },
                ]);
                a.expect(await cl.uidl(1)).toEqual({ msg: 1, uid: "u-alpha" });
                verify.rejectsAll(a, (arg) => cl.uidl(arg), [0, -1, "1"]);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("retr", (t) => {
        t.it("retrieves dot-unstuffed message bytes and enforces limits.messageBytes", async (a) => {
            const bigMsg = "Subject: big\r\n\r\n" + "B".repeat(2048) + "\r\n";
            const srv = fakePop3({ msgs: [DOT_MSG, bigMsg] });
            const cl = new Pop3Client(baseOpts(srv, { limits: { messageBytes: 1024 } }));
            try {
                await cl.connect();
                const raw = await cl.retr(1);
                a.expect(raw).toBeInstanceOf(Uint8Array);
                a.expect(dec.decode(raw)).toBe(DOT_MSG);

                let err = null;
                try {
                    await cl.retr(2);
                } catch (e) {
                    err = e;
                }
                a.expect(err).not.toBeNull();
                a.expect(err.code).toBe("POP3_PROTOCOL");
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("retrStream", (t) => {
        t.it("streams dot-unstuffed bytes via ReadableStream and supports AbortSignal", async (a) => {
            const srv = fakePop3({ msgs: [DOT_MSG, SECOND_MSG] });
            const cl = new Pop3Client(baseOpts(srv));
            try {
                await cl.connect();
                const stream = cl.retrStream(1);
                const reader = stream.getReader();
                let out = "";
                for (;;) {
                    const { value, done } = await reader.read();
                    if (done) {
                        break;
                    }
                    out += dec.decode(value);
                }
                a.expect(out).toBe(DOT_MSG);

                const ac = new AbortController();
                ac.abort();
                const abortedStream = cl.retrStream(2, { signal: ac.signal });
                let streamErr = null;
                try {
                    await abortedStream.getReader().read();
                } catch (e) {
                    streamErr = e;
                }
                a.expect(streamErr).not.toBeNull();

                await cl.noop();
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("top", (t) => {
        t.it("fetches headers plus requested body lines and validates arguments", async (a) => {
            const srv = fakePop3({ msgs: [DOT_MSG] });
            const cl = new Pop3Client(baseOpts(srv));
            try {
                await cl.connect();
                const hdrOnly = dec.decode(await cl.top(1, 0));
                a.expect(hdrOnly).toBe("Subject: Dot test\r\n\r\n");

                const twoLines = dec.decode(await cl.top(1, 2));
                a.expect(twoLines).toBe("Subject: Dot test\r\n\r\nline1\r\n.dotline\r\n");

                verify.rejectsAll(a, (n) => cl.top(1, n), [-1, 1.5, "0"]);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("lang", (t) => {
        t.it("lists languages, selects a language tag, and rejects invalid ranges", async (a) => {
            const srv = fakePop3({
                caps: [...CAPS, "LANG"],
                on(cmd) {
                    if (cmd.verb === "LANG") {
                        if (!cmd.args) {
                            return "+OK Language listing follows\r\nen English\r\nfr French\r\n.";
                        }
                        return "+OK " + cmd.args + " language active";
                    }
                },
            });
            const cl = new Pop3Client(baseOpts(srv));
            try {
                await cl.connect();
                const langs = await cl.lang();
                a.expect(langs).toEqual([
                    { tag: "en", description: "English" },
                    { tag: "fr", description: "French" },
                ]);
                const sel = await cl.lang("fr");
                a.expect(sel.tag).toBe("fr");
                a.expect(sel.text).toContain("language active");

                a.expect(() => cl.lang("bad tag!")).toThrow(RangeError);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("dele", (t) => {
        t.it("marks messages for deletion, rset unmarks, close commits, and dispose discards", async (a) => {
            const srv1 = fakePop3({ msgs: [DOT_MSG, SECOND_MSG] });
            const cl1 = new Pop3Client(baseOpts(srv1));
            const srv2 = fakePop3({ msgs: [DOT_MSG, SECOND_MSG] });
            const cl2 = new Pop3Client(baseOpts(srv2));
            try {
                await cl1.connect();
                await cl1.dele(1);
                await cl1.rset();
                await cl1.dele(2);
                await cl1.noop();
                await cl1.close();
                a.expect(srv1.st.committed).toEqual([2]);

                await cl2.connect();
                await cl2.dele(1);
                cl2.dispose();
                a.expect(srv2.st.committed).toBeNull();
            } finally {
                cl1.dispose();
                cl2.dispose();
                srv1.close();
                srv2.close();
            }
        });
    });

    c.fn("stats", (t) => {
        t.it("reports commands, bytesIn, and bytesOut counters", async (a) => {
            const srv = fakePop3({ msgs: [DOT_MSG] });
            const cl = new Pop3Client(baseOpts(srv));
            try {
                await cl.connect();
                await cl.noop();
                const st = cl.stats();
                a.expect(st.commands).toBeGreaterThanOrEqual(1);
                a.expect(st.bytesIn).toBeGreaterThan(0);
                a.expect(st.bytesOut).toBeGreaterThan(0);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), asyncDispose, dispose(), Symbol.dispose, and closed property", async (a) => {
            const srv = fakePop3({ msgs: [DOT_MSG] });
            try {
                let refAsync = null;
                {
                    await using cl = new Pop3Client(baseOpts(srv));
                    refAsync = cl;
                    await cl.connect();
                    a.expect(cl.closed).toBe(false);
                    a.expect(cl[Symbol.asyncDispose]).toBeTypeOf("function");
                    a.expect(cl[Symbol.dispose]).toBeTypeOf("function");
                }
                a.expect(refAsync.closed).toBe(true);

                let refSync = null;
                {
                    using cl2 = new Pop3Client(baseOpts(srv));
                    refSync = cl2;
                    a.expect(cl2.closed).toBe(false);
                }
                a.expect(refSync.closed).toBe(true);
            } finally {
                srv.close();
            }
        });
    });
});

await m.run();

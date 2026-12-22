// covers: contract dyna:imap.* -- spec for ImapClient, encodeMailboxName, decodeMailboxName, TLS, SASL, IDLE, download
import { describeModule, verify } from "dyna:test";
import { ImapClient, encodeMailboxName, decodeMailboxName } from "dyna:imap";
import * as file from "dyna:file";
import { fakeImap, CAPS, dec, enc } from "./imap_fake.js";
import { testCert } from "../lib/services.js";

const m = describeModule("dyna:imap");

let tmpDir = null;
let cert = null;

m.beforeAll(() => {
    tmpDir = file.makeTempDir("imap_fn_spec_");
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

m.fn("encodeMailboxName", (t) => {
    t.it("encodes ASCII, ampersand, Unicode mUTF-7, and UTF-8 passthrough", (a) => {
        a.expect(encodeMailboxName("INBOX")).toBe("INBOX");
        a.expect(encodeMailboxName("R&D")).toBe("R&-D");
        a.expect(encodeMailboxName("Entwürfe")).toBe("Entw&APw-rfe");
        a.expect(encodeMailboxName("Entwürfe", true)).toBe("Entwürfe");
        a.expect(encodeMailboxName("R&D", true)).toBe("R&D");
    });

    t.it("rejects NUL, lone surrogates, non-strings, hostile args, and preserves prototypes", (a) => {
        verify.rejectsAll(a, (x) => encodeMailboxName(x), [null, undefined, 123, {}, "a\0b", "\uD800", "\uDC00"], TypeError);
        verify.hostileArgs(a, (x) => encodeMailboxName(x));
        verify.prototypeIntegrity(a, () => {
            encodeMailboxName("Archive/2026");
        });
    });
});

m.fn("decodeMailboxName", (t) => {
    t.it("roundtrips mUTF-7 and UTF-8 mailbox names", (a) => {
        for (const name of ["INBOX", "R&D", "Entwürfe", "日本語/フォルダ", "A&B&C"]) {
            a.expect(decodeMailboxName(encodeMailboxName(name))).toBe(name);
            a.expect(decodeMailboxName(encodeMailboxName(name, true), true)).toBe(name);
        }
    });

    t.it("rejects non-canonical or malformed mUTF-7 and hostile args", (a) => {
        verify.rejectsAll(
            a,
            (x) => decodeMailboxName(x),
            [null, undefined, 42, "&", "&A-", "&AAA", "a\0b", "\uD800"],
            TypeError,
        );
        verify.hostileArgs(a, (x) => decodeMailboxName(x));
    });
});

m.cls("ImapClient", (c) => {
    c.fn("constructor", (t) => {
        t.it("validates ImapOptions, limits, dyna, hostile args, and preserves prototypes", (a) => {
            verify.rejectsAll(
                a,
                (arg) => new ImapClient(arg),
                [
                    null,
                    undefined,
                    {},
                    { host: 123 },
                    { host: "127.0.0.1", unknownKey: 1 },
                    { host: "127.0.0.1", port: 0 },
                    { host: "127.0.0.1", port: 70000 },
                    { host: "127.0.0.1", tls: "bogus" },
                    { host: "127.0.0.1", mechanisms: [] },
                    { host: "127.0.0.1", mechanisms: ["NO_SUCH"] },
                    { host: "127.0.0.1", idleRefreshMs: 500 },
                    { host: "127.0.0.1", connectTimeoutMs: 0 },
                    { host: "127.0.0.1", commandTimeoutMs: 0 },
                    { host: "127.0.0.1", scramMaxIterations: 100 },
                    { host: "127.0.0.1", clientId: { "": "v" } },
                    { host: "127.0.0.1", limits: { lineBytes: 10 } },
                    { host: "127.0.0.1", limits: { unknownLimit: 1 } },
                    { host: "127.0.0.1", dyna: { unknownMeta: true } },
                    { host: "127.0.0.1", meta: { pipelining: true } },
                    { host: "bad\r\nhost" },
                ],
            );
            verify.hostileArgs(a, (arg) => new ImapClient(arg));
            verify.prototypeIntegrity(a, () => {
                const cl = new ImapClient({
                    host: "127.0.0.1",
                    port: 143,
                    tls: "none",
                    user: "u",
                    pass: "p",
                    insecureAuth: true,
                    enable: ["CONDSTORE", "UTF8=ACCEPT"],
                    idleRefreshMs: 5000,
                    clientId: { name: "dyna-spec", version: "1.0" },
                    limits: { lineBytes: 16384, literalBytes: 1048576, responseBytes: 2097152, depth: 32, items: 10000 },
                    dyna: { pipelining: true, condstore: true, literalPlus: true, binary: true, nulInLiterals: false },
                });
                cl.dispose();
            });
        });
    });

    c.fn("connect", (t) => {
        t.it("connects idempotently, populates capabilities, sends ENABLE and ID, and enforces pre-connect gate", async (a) => {
            const srv = fakeImap();
            const cl = new ImapClient(baseOpts(srv, { clientId: { name: "spec-client", version: "1.0" } }));
            try {
                let preErr = null;
                try {
                    await cl.noop();
                } catch (e) {
                    preErr = e;
                }
                a.expect(preErr).not.toBeNull();
                a.expect(preErr.code).toBe("IMAP_CLOSED");

                await cl.connect();
                await cl.connect();
                a.expect(cl.capabilities.has("IMAP4REV2")).toBe(true);
                a.expect(cl.capabilities.has("CONDSTORE")).toBe(true);
                a.expect(srv.st.id).toContain("spec-client");
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });

        t.it("supports SCRAM-SHA-256, LOGIN, OAUTHBEARER, implicit TLS, and rejects bad TLS or insecure auth", async (a) => {
            const srvScram = fakeImap({ caps: CAPS + " AUTH=SCRAM-SHA-256 AUTH=OAUTHBEARER" });
            const clScram = new ImapClient(baseOpts(srvScram, { mechanisms: ["SCRAM-SHA-256"] }));
            const srvLogin = fakeImap({ caps: "IMAP4rev1" });
            const clLogin = new ImapClient(baseOpts(srvLogin, { mechanisms: ["LOGIN"] }));
            const srvOauth = fakeImap({ caps: CAPS + " AUTH=OAUTHBEARER" });
            const clOauth = new ImapClient(baseOpts(srvOauth, { pass: undefined, token: "tok-xyz", mechanisms: ["OAUTHBEARER"] }));
            const clNoInsecure = new ImapClient(baseOpts(srvScram, { insecureAuth: false }));
            const clStarttlsMissing = new ImapClient({
                host: "127.0.0.1",
                port: srvScram.port,
                tls: "starttls",
                user: "user",
                pass: "pencil",
            });

            try {
                await clScram.connect();
                a.expect(srvScram.st.mech).toBe("SCRAM-SHA-256");
                await clScram.close();

                await clLogin.connect();
                a.expect(srvLogin.st.login).toContain("user");
                await clLogin.close();

                await clOauth.connect();
                a.expect(srvOauth.st.mech).toBe("OAUTHBEARER");
                await clOauth.close();

                let eAuth = null;
                try {
                    await clNoInsecure.connect();
                } catch (e) {
                    eAuth = e;
                }
                a.expect(eAuth).not.toBeNull();
                a.expect(eAuth.code).toBe("IMAP_AUTH");

                let eTls = null;
                try {
                    await clStarttlsMissing.connect();
                } catch (e) {
                    eTls = e;
                }
                a.expect(eTls).not.toBeNull();
                a.expect(eTls.code).toBe("IMAP_TLS");

                if (cert) {
                    const srvTls = fakeImap({ tls: { cert: cert.cert, key: cert.key } });
                    const clTls = new ImapClient({
                        host: "127.0.0.1",
                        port: srvTls.port,
                        tls: "implicit",
                        ca: cert.ca,
                        servername: "localhost",
                        user: "user",
                        pass: "pencil",
                    });
                    const clWrongHost = new ImapClient({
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
                        await clTls.noop();
                        await clTls.close();

                        let eHost = null;
                        try {
                            await clWrongHost.connect();
                        } catch (e) {
                            eHost = e;
                        }
                        a.expect(eHost).not.toBeNull();
                        a.expect(eHost.code).toBe("IMAP_TLS");
                    } finally {
                        clTls.dispose();
                        clWrongHost.dispose();
                        srvTls.close();
                    }
                }
            } finally {
                clScram.dispose();
                clLogin.dispose();
                clOauth.dispose();
                clNoInsecure.dispose();
                clStarttlsMissing.dispose();
                srvScram.close();
                srvLogin.close();
                srvOauth.close();
            }
        });
    });

    c.fn("namespaces", (t) => {
        t.it("parses personal, other, and shared namespaces", async (a) => {
            const srv = fakeImap();
            const cl = new ImapClient(baseOpts(srv));
            try {
                await cl.connect();
                const ns = await cl.namespaces();
                a.expect(ns.personal).toEqual([["", "/"], ["~", "/"]]);
                a.expect(ns.other).toEqual([["#users/", "/"]]);
                a.expect(ns.shared).toEqual([]);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("list", (t) => {
        t.it("lists mailboxes with specialUse, subscribed, and LIST-STATUS", async (a) => {
            const srv = fakeImap({
                on(cmd) {
                    if (cmd.verb === "LIST") {
                        return (
                            '* LIST (\\HasNoChildren) "/" "INBOX"\r\n' +
                            '* STATUS "INBOX" (MESSAGES 5 UNSEEN 2)\r\n' +
                            '* LIST (\\HasNoChildren \\Sent) "/" "Sent"\r\n' +
                            '* STATUS "Sent" (MESSAGES 3 UNSEEN 0)\r\n' +
                            "$T OK LIST done"
                        );
                    }
                },
            });
            const cl = new ImapClient(baseOpts(srv));
            try {
                await cl.connect();
                const boxes = await cl.list("", "*", { subscribed: true, specialUse: true, status: ["messages", "unseen"] });
                a.expect(boxes).toHaveLength(2);
                a.expect(boxes[0].name).toBe("INBOX");
                a.expect(boxes[0].delimiter).toBe("/");
                a.expect(boxes[0].status.messages).toBe(5);
                a.expect(boxes[0].status.unseen).toBe(2);
                a.expect(boxes[1].name).toBe("Sent");
                a.expect(boxes[1].specialUse).toBe("\\Sent");
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("status", (t) => {
        t.it("parses messages, unseen, uidNext, uidValidity, deleted, size, and highestModseq", async (a) => {
            const srv = fakeImap({
                on(cmd) {
                    if (cmd.verb === "STATUS") {
                        return '* STATUS "INBOX" (MESSAGES 10 UNSEEN 3 UIDNEXT 50 UIDVALIDITY 99 DELETED 1 SIZE 4096 HIGHESTMODSEQ 777)\r\n$T OK';
                    }
                },
            });
            const cl = new ImapClient(baseOpts(srv));
            try {
                await cl.connect();
                const st = await cl.status("INBOX", ["messages", "unseen", "uidNext", "uidValidity", "deleted", "size", "highestModseq"]);
                a.expect(st.messages).toBe(10);
                a.expect(st.unseen).toBe(3);
                a.expect(st.uidNext).toBe(50);
                a.expect(st.uidValidity).toBe(99);
                a.expect(st.deleted).toBe(1);
                a.expect(st.size).toBe(4096n);
                a.expect(st.highestModseq).toBe(777n);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("create", (t) => {
        t.it("supports create (with specialUse), rename, subscribe, unsubscribe, and delete", async (a) => {
            const seen = [];
            const srv = fakeImap({
                on(cmd) {
                    if (["CREATE", "RENAME", "SUBSCRIBE", "UNSUBSCRIBE", "DELETE"].includes(cmd.verb)) {
                        seen.push(cmd.verb + " " + cmd.args);
                        return "$T OK";
                    }
                },
            });
            const cl = new ImapClient(baseOpts(srv));
            try {
                await cl.connect();
                await cl.create("Archive", { specialUse: "\\Archive" });
                await cl.subscribe("Archive");
                await cl.rename("Archive", "OldArchive");
                await cl.unsubscribe("OldArchive");
                await cl.delete("OldArchive");
                a.expect(seen[0]).toContain("CREATE");
                a.expect(seen[0]).toContain("\\Archive");
                a.expect(seen[1]).toContain("SUBSCRIBE");
                a.expect(seen[2]).toContain("RENAME");
                a.expect(seen[3]).toContain("UNSUBSCRIBE");
                a.expect(seen[4]).toContain("DELETE");
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("select", (t) => {
        t.it("selects read-write, read-only (EXAMINE), qresync with VANISHED, and unselects", async (a) => {
            const srv = fakeImap({
                caps: CAPS + " QRESYNC",
                on(cmd) {
                    if (cmd.verb === "SELECT" && cmd.args.includes("QRESYNC")) {
                        return (
                            "* 5 EXISTS\r\n" +
                            "* FLAGS (\\Seen \\Deleted)\r\n" +
                            "* OK [PERMANENTFLAGS (\\Seen \\Deleted)] ok\r\n" +
                            "* OK [UIDVALIDITY 42] ok\r\n" +
                            "* OK [UIDNEXT 100] ok\r\n" +
                            "* OK [HIGHESTMODSEQ 55] ok\r\n" +
                            "* VANISHED (EARLIER) 10:12,15\r\n" +
                            "$T OK [READ-WRITE] selected"
                        );
                    }
                },
            });
            const cl = new ImapClient(baseOpts(srv, { enable: ["QRESYNC", "UTF8=ACCEPT"] }));
            try {
                await cl.connect();
                a.expect(cl.selected).toBeNull();

                const s1 = await cl.select("INBOX", { readOnly: true });
                a.expect(s1.name).toBe("INBOX");
                a.expect(s1.readOnly).toBe(true);
                a.expect(s1.exists).toBe(18);
                a.expect(s1.uidValidity).toBe(3857529045);
                a.expect(s1.uidNext).toBe(4392);
                a.expect(s1.highestModseq).toBe(715194045007n);
                a.expect(cl.selected.name).toBe("INBOX");

                const s2 = await cl.select("INBOX", {
                    qresync: { uidValidity: 42, modseq: 50n, knownUids: "1:100", seqMatch: { seqs: "1:2", uids: "20:21" } },
                });
                a.expect(s2.readOnly).toBe(false);
                a.expect(Array.from(s2.vanished)).toEqual([10, 11, 12, 15]);

                await cl.unselect();
                a.expect(cl.selected).toBeNull();
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("fetch", (t) => {
        t.it("streams messages with envelope, bodyStructure, flags, size, sections, and supports early return()", async (a) => {
            const srv = fakeImap({
                on(cmd) {
                    if (cmd.verb === "FETCH" || cmd.verb === "UID FETCH") {
                        return (
                            '* 1 FETCH (UID 101 FLAGS (\\Seen) RFC822.SIZE 128 INTERNALDATE "17-Jul-1996 02:44:25 -0700" ' +
                            'ENVELOPE ("Wed, 17 Jul 1996 02:44:25 -0700" "Hello" (("Alice" NIL "alice" "example.test")) NIL NIL (("Bob" NIL "bob" "example.test")) NIL NIL NIL "<m1@example.test>") ' +
                            'BODYSTRUCTURE ("TEXT" "PLAIN" ("CHARSET" "UTF-8") NIL NIL "7BIT" 12 1 NIL NIL NIL NIL) ' +
                            'BODY[HEADER] {15}\r\nSubject: Hi\r\n\r\n)\r\n' +
                            '* 2 FETCH (UID 102 FLAGS () RFC822.SIZE 64 BODY[HEADER] {15}\r\nSubject: M2\r\n\r\n)\r\n' +
                            "$T OK FETCH done"
                        );
                    }
                },
            });
            const cl = new ImapClient(baseOpts(srv));
            try {
                await cl.connect();
                await cl.select("INBOX");

                const msgs = [];
                for await (const msg of cl.fetch([101, 102], {
                    uid: true,
                    flags: true,
                    envelope: true,
                    bodyStructure: true,
                    internalDate: true,
                    size: true,
                    sections: ["HEADER"],
                })) {
                    msgs.push(msg);
                }
                a.expect(msgs).toHaveLength(2);
                a.expect(msgs[0].seq).toBe(1);
                a.expect(msgs[0].uid).toBe(101);
                a.expect(msgs[0].flags).toEqual(["\\Seen"]);
                a.expect(msgs[0].size).toBe(128);
                a.expect(msgs[0].internalDate).toBeTypeOf("number");
                a.expect(msgs[0].envelope.subject).toBe("Hello");
                a.expect(msgs[0].envelope.from[0].address).toBe("alice@example.test");
                a.expect(msgs[0].bodyStructure.type).toBe("text");
                a.expect(msgs[0].bodyStructure.subtype).toBe("plain");
                a.expect(dec.decode(msgs[0].sections["HEADER"])).toBe("Subject: Hi\r\n\r\n");

                const it = cl.fetch("101:102", { uid: true });
                const first = await it.next();
                a.expect(first.done).toBe(false);
                const ret = await it.return();
                a.expect(ret.done).toBe(true);

                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("search", (t) => {
        t.it("supports ESEARCH with boolean/date/size/header/flag/modseq criteria", async (a) => {
            let lastSearch = "";
            const srv = fakeImap({
                on(cmd) {
                    if (cmd.verb === "SEARCH" || cmd.verb === "UID SEARCH") {
                        lastSearch = cmd.full;
                        return `* ESEARCH (TAG "${cmd.tag}") UID MIN 10 MAX 30 COUNT 3 ALL 10,20,30 MODSEQ 99\r\n$T OK`;
                    }
                },
            });
            const cl = new ImapClient(baseOpts(srv));
            try {
                await cl.connect();
                await cl.select("INBOX");
                const res = await cl.search(
                    {
                        and: [
                            { flag: "\\Seen" },
                            { not: { flag: "\\Deleted" } },
                            { or: [{ from: "alice" }, { subject: "report" }] },
                            { header: "X-Tag", value: "v1" },
                            { since: new Date("2026-01-01T00:00:00Z") },
                            { larger: 10 },
                            { smaller: 10000 },
                            { modseq: 5n },
                        ],
                    },
                    { uid: true },
                );
                a.expect(Array.from(res.all)).toEqual([10, 20, 30]);
                a.expect(res.min).toBe(10);
                a.expect(res.max).toBe(30);
                a.expect(res.count).toBe(3);
                a.expect(res.modseq).toBe(99n);
                a.expect(lastSearch).toContain("UID SEARCH");
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("store", (t) => {
        t.it("supports add, remove, set, silent, and unchangedSince MODIFIED response", async (a) => {
            const srv = fakeImap({
                on(cmd) {
                    if (cmd.verb === "STORE" || cmd.verb === "UID STORE") {
                        return "$T OK [MODIFIED 7,9] done";
                    }
                },
            });
            const cl = new ImapClient(baseOpts(srv));
            try {
                await cl.connect();
                await cl.select("INBOX");
                const r1 = await cl.store("7:9", "add", ["\\Seen"], { uid: true, silent: true, unchangedSince: 10n });
                a.expect(Array.from(r1.modified)).toEqual([7, 9]);
                await cl.store(1, "remove", ["\\Flagged"]);
                await cl.store(new Uint32Array([1, 2]), "set", ["\\Seen"]);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("copy", (t) => {
        t.it("parses COPYUID for copy and move", async (a) => {
            const srv = fakeImap({
                on(cmd) {
                    if (cmd.verb === "COPY" || cmd.verb === "UID COPY") {
                        return "$T OK [COPYUID 55 1:2 101:102] copied";
                    }
                    if (cmd.verb === "MOVE" || cmd.verb === "UID MOVE") {
                        return "* OK [COPYUID 66 3 203] moved\r\n$T OK moved";
                    }
                },
            });
            const cl = new ImapClient(baseOpts(srv));
            try {
                await cl.connect();
                await cl.select("INBOX");
                const cp = await cl.copy("1:2", "Archive", { uid: true });
                a.expect(cp.uidValidity).toBe(55);
                a.expect(Array.from(cp.source)).toEqual([1, 2]);
                a.expect(Array.from(cp.dest)).toEqual([101, 102]);

                const mv = await cl.move(3, "Trash", { uid: true });
                a.expect(mv.uidValidity).toBe(66);
                a.expect(Array.from(mv.source)).toEqual([3]);
                a.expect(Array.from(mv.dest)).toEqual([203]);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("append", (t) => {
        t.it("appends string and binary Uint8Array with flags, date, and APPENDUID", async (a) => {
            const srv = fakeImap({
                on(cmd) {
                    if (cmd.verb === "APPEND") {
                        return "$T OK [APPENDUID 77 501] appended";
                    }
                },
            });
            const cl = new ImapClient(baseOpts(srv));
            try {
                await cl.connect();
                const r1 = await cl.append("INBOX", "Subject: A\r\n\r\nHi\r\n", {
                    flags: ["\\Seen"],
                    date: new Date("2026-05-01T12:00:00Z"),
                });
                a.expect(r1).toEqual({ uidValidity: 77, uid: 501 });

                const r2 = await cl.append("INBOX", enc.encode("Subject: B\r\n\r\nBin\r\n"));
                a.expect(r2.uid).toBe(501);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("expunge", (t) => {
        t.it("returns expunged sequence numbers for EXPUNGE and UID EXPUNGE", async (a) => {
            const srv = fakeImap({
                on(cmd) {
                    if (cmd.verb === "EXPUNGE" || cmd.verb === "UID EXPUNGE") {
                        return "* 2 EXPUNGE\r\n* 4 EXPUNGE\r\n$T OK expunged";
                    }
                },
            });
            const cl = new ImapClient(baseOpts(srv));
            try {
                await cl.connect();
                await cl.select("INBOX");
                const e1 = await cl.expunge();
                a.expect(Array.from(e1)).toEqual([2, 4]);
                const e2 = await cl.expunge([10, 12]);
                a.expect(Array.from(e2)).toEqual([2, 4]);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("idle", (t) => {
        t.it("streams unsolicited events via onEvent, shares active promise, and completes on done()", async (a) => {
            const events = [];
            let resolveEvents = null;
            const gotEvents = new Promise((r) => {
                resolveEvents = r;
            });
            const srv = fakeImap({
                onIdle(x) {
                    x.send("* 19 EXISTS\r\n* 2 EXPUNGE\r\n* OK [ALERT] mailbox notice\r\n");
                },
            });
            const cl = new ImapClient(baseOpts(srv));
            try {
                await cl.connect();
                await cl.select("INBOX");
                cl.onEvent = (ev) => {
                    events.push(ev);
                    if (events.length >= 3) {
                        resolveEvents();
                    }
                };
                a.expect(cl.onEvent).toBeTypeOf("function");

                const p1 = cl.idle();
                const p2 = cl.idle();
                const idle = await p1;
                const idle2 = await p2;
                a.expect(idle).toBe(idle2);
                a.expect(idle.active).toBe(true);

                await gotEvents;
                await cl.noop();
                await idle.done();
                await idle.ended;
                a.expect(idle.active).toBe(false);
                a.expect(events.some((e) => e.type === "exists" && e.count === 19)).toBe(true);
                a.expect(events.some((e) => e.type === "expunge" && e.seq === 2)).toBe(true);
                a.expect(events.some((e) => e.type === "alert" && e.text.includes("mailbox notice"))).toBe(true);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("download", (t) => {
        t.it("streams partial-FETCH chunks via ReadableStream<Uint8Array>", async (a) => {
            const payload = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
            const srv = fakeImap({
                on(cmd) {
                    if (cmd.verb === "FETCH" || cmd.verb === "UID FETCH") {
                        const pm = /<(\d+)\.(\d+)>/.exec(cmd.full);
                        const off = pm ? Number(pm[1]) : 0;
                        const cnt = pm ? Number(pm[2]) : payload.length;
                        const slice = payload.slice(off, off + cnt);
                        return `* 1 FETCH (UID 101 BODY[TEXT]<${off}> {${slice.length}}\r\n${slice})\r\n$T OK`;
                    }
                },
            });
            const cl = new ImapClient(baseOpts(srv));
            try {
                await cl.connect();
                await cl.select("INBOX");
                const stream = cl.download(1, "TEXT", { chunkBytes: 10, peek: true });
                const reader = stream.getReader();
                let out = "";
                for (;;) {
                    const { value, done } = await reader.read();
                    if (done) {
                        break;
                    }
                    out += dec.decode(value);
                }
                a.expect(out).toBe(payload);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("stats", (t) => {
        t.it("reports commands, bytesIn, bytesOut, rttP50Us, rttP99Us", async (a) => {
            const srv = fakeImap();
            const cl = new ImapClient(baseOpts(srv));
            try {
                await cl.connect();
                await cl.noop();
                const st = cl.stats();
                a.expect(st.commands).toBeGreaterThanOrEqual(1);
                a.expect(st.bytesIn).toBeGreaterThan(0);
                a.expect(st.bytesOut).toBeGreaterThan(0);
                a.expect(st.rttP50Us).toBeTypeOf("number");
                a.expect(st.rttP99Us).toBeTypeOf("number");
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), asyncDispose, dispose(), Symbol.dispose, and closed property", async (a) => {
            const srv = fakeImap();
            try {
                let refAsync = null;
                {
                    await using cl = new ImapClient(baseOpts(srv));
                    refAsync = cl;
                    await cl.connect();
                    a.expect(cl.closed).toBe(false);
                    a.expect(cl[Symbol.asyncDispose]).toBeTypeOf("function");
                    a.expect(cl[Symbol.dispose]).toBeTypeOf("function");
                }
                a.expect(refAsync.closed).toBe(true);

                let refSync = null;
                {
                    using cl2 = new ImapClient(baseOpts(srv));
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

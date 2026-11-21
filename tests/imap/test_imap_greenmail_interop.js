// covers: integration dyna:imap.ImapClient dyna:smtp.SmtpClient -- mail in through SMTP, out through IMAP, against GreenMail
// test_imap_greenmail_interop.js -- end to end against GreenMail 2.1.15 (independent Java IMAP4rev1/SMTP server, not our
// fake) on per-process ports (pickGreenmail, so parallel rel/san runs never share one), started and stopped here (tests/imap/greenmail.js). Mail goes in through dyna:smtp and comes
// back through dyna:imap: envelope, BODY[TEXT] bytes, flags, search, copy/move/expunge, append with LITERAL+, a 2 MiB
// message byte-exact, 32 pipelined commands, a non-ASCII mailbox name (modified UTF-7 on the wire). Security against a
// real server: default tls (STARTTLS required) refuses a server without it, cleartext without insecureAuth refuses,
// implicit TLS verifies a pinned CA and rejects an unknown one. A missing java/jar skips; a busy port or failed start fails.
import { suite } from "../lib/kit.js";
import { ImapClient } from "dyna:imap";
import { SmtpClient } from "dyna:smtp";
import { pickGreenmail } from "./greenmail.js";

const t = suite("test_imap_greenmail_interop");
let P = { imap: 0, imaps: 0, smtp: 0, api: 0 };
let gm = null;

t.before(async () => { gm = await pickGreenmail(); if (gm.ok) P = { imap: gm.imap, imaps: gm.imaps, smtp: gm.smtp }; });
t.after(async () => { if (gm && gm.ok) await gm.stop(); });

function need(a) { if (gm && gm.ok) return; if (gm && gm.missing) a.skip("greenmail: " + gm.why); throw new Error("greenmail: " + (gm ? gm.why : "not started")); }
const plain = (o = {}) => new ImapClient({ host: "127.0.0.1", port: P.imap, tls: "none", insecureAuth: true, user: "user", pass: "pencil", connectTimeoutMs: 10000, commandTimeoutMs: 10000, ...o });
const te = new TextEncoder(), td = new TextDecoder();

async function smtpSend(subject, body) {
    const s = new SmtpClient({ host: "127.0.0.1", port: P.smtp, tls: "none", name: "client.test", connectTimeoutMs: 10000 });
    const data = `From: Ann <ann@example.test>\r\nTo: User <user@example.test>\r\nSubject: ${subject}\r\nMessage-ID: <${subject.replace(/\W/g, "")}@client.test>\r\n\r\n${body}`;
    const r = await s.send({ from: "ann@example.test", to: "user@example.test", data });
    await s.close();
    return r;
}

async function drain(it) { const out = []; for await (const m of it) out.push(m); return out; }

t.test("SMTP in, IMAP out: envelope, BODY[TEXT] bytes, flags, search", async (a) => {
    need(a);
    await smtpSend("hello interop", "line one\r\nline two\r\n");
    const c = plain();
    await c.connect();
    a.ok(c.capabilities.has("IMAP4REV1"), "rev1 server");
    const sel = await c.select("INBOX");
    a.eq(sel.exists, 1, "one message delivered");
    const [m] = await drain(c.fetch("1", { uid: true, flags: true, envelope: true, size: true, sections: [{ section: "TEXT", peek: true }] }));
    a.eq(m.envelope.subject, "hello interop");
    a.eq(m.envelope.from[0].address, "ann@example.test");
    a.eq(m.envelope.messageId, "<hellointerop@client.test>");
    a.eq(td.decode(m.sections["TEXT"]), "line one\r\nline two", "body bytes exact (GreenMail drops the CRLF before the final dot; a raw SMTP session stores the same 18 octets)");
    a.ok(!m.flags.includes("\\Seen"), "peek does not set \\Seen");
    await c.store("1", "add", ["\\Flagged"]);
    const s = await c.search({ and: [{ subject: "interop" }, { flag: "\\Flagged" }] });
    a.deep(Array.from(s.all), [1], "search finds the flagged message");
    await c.close();
});

t.test("mailbox ops: create, list, append LITERAL+, copy, move, expunge, rename, delete, non-ASCII name", async (a) => {
    need(a);
    const c = plain();
    await c.connect();
    await c.create("Archive");
    await c.create("Entwürfe");
    const names = (await c.list("", "*")).map((x) => x.name);
    a.ok(names.includes("Archive") && names.includes("Entwürfe"), "LIST returns both, decoded: " + names.join(","));
    const msg = "Subject: appended\r\n\r\n" + "x".repeat(5000) + "\r\n";
    await c.append("Archive", msg, { flags: ["\\Seen"] });
    const st = await c.status("Archive", ["messages"]);
    a.eq(st.messages, 1, "APPEND landed");
    await c.select("Archive");
    await c.copy("1", "Entwürfe");
    a.eq((await c.status("Entwürfe", ["messages"])).messages, 1, "COPY to a non-ASCII mailbox");
    await c.move("1", "INBOX");
    a.eq(c.selected.exists, 0, "MOVE removed it from Archive");
    await c.select("Entwürfe");
    await c.store("1", "add", ["\\Deleted"]);
    await c.expunge();
    a.eq(c.selected.exists, 0, "EXPUNGE");
    await c.unselect().catch(() => c.select("INBOX"));
    await c.rename("Archive", "Archive2");
    await c.delete("Archive2");
    await c.delete("Entwürfe");
    const left = (await c.list("", "*")).map((x) => x.name);
    a.ok(!left.includes("Archive2") && !left.includes("Entwürfe"), "renamed and deleted");
    await c.close();
});

t.test("2 MiB message round trip is byte-exact", async (a) => {
    need(a);
    const c = plain();
    await c.connect();
    await c.create("Big");
    const body = new Uint8Array(2 * 1024 * 1024);
    for (let i = 0; i < body.length; i++) body[i] = 32 + (i * 7919 % 90);
    for (let i = 998; i < body.length; i += 1000) { body[i] = 13; body[i + 1] = 10; }
    const head = te.encode("Subject: big\r\n\r\n");
    const msg = new Uint8Array(head.length + body.length);
    msg.set(head); msg.set(body, head.length);
    await c.append("Big", msg);
    await c.select("Big");
    const [m] = await drain(c.fetch("1", { size: true, sections: [{ section: "", peek: true }] }));
    a.eq(m.size, msg.length, "RFC822.SIZE");
    const got = m.sections[""];
    a.eq(got.length, msg.length, "length");
    let same = true;
    for (let i = 0; i < msg.length && same; i++) same = got[i] === msg[i];
    a.ok(same, "bytes equal");
    await c.delete("Big").catch(() => {});
    await c.close();
});

t.test("32 pipelined commands all complete in order", async (a) => {
    need(a);
    const c = plain();
    await c.connect();
    const ps = [];
    for (let i = 0; i < 32; i++) ps.push(i % 2 ? c.noop() : c.status("INBOX", ["messages", "uidNext"]));
    const r = await Promise.all(ps);
    a.eq(r.length, 32);
    a.ok(r.filter((x) => x && typeof x.messages === "number").length === 16, "16 STATUS results");
    const st = c.stats();
    a.ok(st.commands >= 33, "commands counted: " + st.commands);
    await c.close();
});

t.test("IDLE against GreenMail: a delivered message wakes it (EXISTS), a command runs between DONE and the resumed IDLE; its partial FETCH lacks the SP", async (a) => {
    need(a);
    const c = plain();
    await c.connect();
    await c.select("INBOX");
    a.ok(c.capabilities.has("IDLE"), "the pinned GreenMail 2.1.15 offers IDLE");
    const ev = [];
    c.onEvent = (e) => ev.push(e);
    const n0 = c.selected.exists;
    const h = await c.idle();
    a.eq(h.active, true);
    await smtpSend("idle wake", "woken\r\n");
    for (let i = 0; i < 400 && !ev.some((e) => e.type === "exists"); i++) await new Promise((r) => setTimeout(r, 25));
    const ex = ev.filter((e) => e.type === "exists").pop();
    a.ok(ex && ex.count === n0 + 1, "EXISTS during IDLE: " + JSON.stringify(ev));
    const s = await c.search({ subject: "idle wake" });
    a.eq(s.count, 1, "SEARCH between DONE and the resumed IDLE");
    a.eq(h.active, true, "IDLE resumed");
    await h.done();
    a.eq(h.active, false);
    const rd = c.download(s.all[0], "TEXT", { chunkBytes: 3 }).getReader();
    await a.rejects(rd.read(), { code: "IMAP_PROTOCOL" }, "GreenMail 2.1.15 sends BODY[TEXT]<0>{3} without the SP RFC 9051 msg-att-static requires: strict parse (Dovecot suite covers download)");
    a.eq(c.closed, true, "the protocol error closed the client");
});

t.test("security against a real server: STARTTLS required, cleartext refused, pinned CA", async (a) => {
    need(a);
    await a.rejects(new ImapClient({ host: "127.0.0.1", port: P.imap, user: "user", pass: "pencil", connectTimeoutMs: 10000 }).connect(), { code: "IMAP_TLS" });
    await a.rejects(plain({ insecureAuth: false }).connect(), { code: "IMAP_AUTH" });
    await a.rejects(plain({ insecureAuth: false, mechanisms: ["SCRAM-SHA-256"] }).connect(), { code: "IMAP_AUTH" });
    const ok = new ImapClient({ host: "127.0.0.1", port: P.imaps, tls: "implicit", ca: gm.ca, servername: "localhost", user: "user", pass: "pencil", connectTimeoutMs: 10000 });
    await ok.connect();
    a.eq((await ok.status("INBOX", ["messages"])).messages >= 0, true, "authenticated over TLS without insecureAuth");
    await ok.close();
    await a.rejects(new ImapClient({ host: "127.0.0.1", port: P.imaps, tls: "implicit", servername: "localhost", user: "user", pass: "pencil", connectTimeoutMs: 10000 }).connect(), { code: "IMAP_TLS" });
    await a.rejects(new ImapClient({ host: "127.0.0.1", port: P.imaps, tls: "implicit", ca: gm.ca, servername: "wrong.example", user: "user", pass: "pencil", connectTimeoutMs: 10000 }).connect(), { code: "IMAP_TLS" });
});

t.test("wrong password is IMAP_AUTH with the server text", async (a) => {
    need(a);
    const e = await a.rejects(plain({ pass: "nope" }).connect(), { code: "IMAP_AUTH" });
    a.ok(e && typeof e.message === "string" && e.message.length > 0, "message: " + (e && e.message));
});

t.test("calls before connect() reject IMAP_CLOSED; calls during connect use the post-login capabilities of a rev1 server", async (a) => {
    need(a);
    const c = plain();
    const code = (p) => p.then(() => "ok", (e) => e.code);
    a.deep(await Promise.all([code(c.list("", "*", { status: ["messages"] })), code(c.select("INBOX", { condstore: true })), code(c.search({ all: true }))]),
        ["IMAP_CLOSED", "IMAP_CLOSED", "IMAP_CLOSED"], "before connect()");
    await smtpSend("postauth shape", "body\r\n");
    const cp = c.connect();
    const lp = c.list("", "*", { status: ["messages"], subscribed: false });
    const sc = code(c.select("INBOX", { condstore: true }));
    const sp = c.select("INBOX");
    const qp = c.search({ subject: "postauth" });
    const sz = code(c.status("INBOX", ["messages", "size"]));
    const ns = code(c.namespaces());
    await cp;
    const caps = c.capabilities;
    a.ok(!caps.has("ESEARCH") && !caps.has("CONDSTORE") && !caps.has("LIST-EXTENDED"), "rev1 without ESEARCH/CONDSTORE/LIST-EXTENDED: " + [...caps].join(" "));
    const l = await lp;
    a.ok(l.some((x) => x.name === "INBOX"), "plain LIST accepted by the server");
    const s = await sp;
    a.eq(await sc, "IMAP_LOCAL", "select condstore without CONDSTORE (I3 gate)");
    a.ok(s.exists >= 1 && s.highestModseq === null, "plain SELECT");
    const q = await qp;
    a.ok(q.count >= 1, "SEARCH without RETURN");
    a.eq(await sz, caps.has("STATUS=SIZE") || caps.has("IMAP4REV2") ? "ok" : "IMAP_LOCAL", "STATUS SIZE gated on the post-login set");
    a.eq(await ns, caps.has("NAMESPACE") || caps.has("IMAP4REV2") ? "ok" : "IMAP_LOCAL", "NAMESPACE gated on the post-login set");
    await c.create("PostAuth");
    const mv = await c.move(q.all[0], "PostAuth", { uid: false }).then(() => "ok", (e) => e.code);
    a.eq(mv, caps.has("MOVE") || caps.has("UIDPLUS") ? "ok" : "IMAP_LOCAL", "MOVE form from the post-login set");
    await c.select("INBOX");
    await c.delete("PostAuth");
    await c.close();
});

await t.run();

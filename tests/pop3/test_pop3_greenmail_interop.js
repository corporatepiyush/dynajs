// covers: dyna:pop3.Pop3Client dyna:smtp.SmtpClient
// test_pop3_greenmail_interop.js -- end to end against GreenMail 2.1.15 (independent Java POP3/SMTP server, not our fake)
// on per-process ports (tests/imap/greenmail.js pickGreenmail), started and stopped here. Mail goes in through dyna:smtp
// and comes out through dyna:pop3: STAT/LIST/UIDL agree, RETR bytes match what was sent, TOP limits the body, a 1 MiB
// message is byte-exact, DELE + QUIT removes it. Not exercised, GreenMail 2.1.15 deviates (raw nc sessions prove both): RSET
// gets two +OK lines (RFC 1939 allows one; this client rejects the extra as unsolicited), and DELE in a session that ends
// without QUIT is still applied (RFC 1939 6 forbids it). Security against a real server: default tls
// (STLS required) refuses a server without it, cleartext without insecureAuth refuses, implicit TLS verifies a pinned CA
// and rejects an unknown one or a wrong name, a wrong password is POP3_AUTH. A missing java/jar skips; a busy port or
// failed start fails.
import { suite } from "../lib/kit.js";
import { Pop3Client } from "dyna:pop3";
import { SmtpClient } from "dyna:smtp";
import { pickGreenmail } from "../imap/greenmail.js";

const t = suite("test_pop3_greenmail_interop");
let gm = null;

t.before(async () => { gm = await pickGreenmail(); });
t.after(async () => { if (gm && gm.ok) await gm.stop(); });

function need(a) { if (gm && gm.ok) return; if (gm && gm.missing) a.skip("greenmail: " + gm.why); throw new Error("greenmail: " + (gm ? gm.why : "not started")); }
const plain = (o = {}) => new Pop3Client({ host: "127.0.0.1", port: gm.pop3, tls: "none", insecureAuth: true, user: "user", pass: "pencil", connectTimeoutMs: 10000, commandTimeoutMs: 10000, ...o });
const te = new TextEncoder(), td = new TextDecoder();

async function smtpSend(data) {
    const s = new SmtpClient({ host: "127.0.0.1", port: gm.smtp, tls: "none", name: "client.test", connectTimeoutMs: 10000 });
    await s.send({ from: "ann@example.test", to: "user@example.test", data });
    await s.close();
}

function eqBytes(x, y) {
    if (x.length !== y.length) return false;
    for (let i = 0; i < x.length; i++) if (x[i] !== y[i]) return false;
    return true;
}

t.test("SMTP in, POP3 out: STAT/LIST/UIDL, RETR, TOP, dot-stuffed line", async (a) => {
    need(a);
    await smtpSend("Subject: first\r\n\r\nhello\r\n.leading dot\r\nbye");
    await smtpSend("Subject: second\r\n\r\n" + "line\r\n".repeat(20) + "end");
    const c = plain();
    await c.connect();
    const st = await c.stat();
    a.eq(st.count, 2, "two messages");
    const ls = await c.list();
    a.eq(ls.length, 2);
    a.eq(ls[0].size + ls[1].size, st.size, "LIST sizes sum to STAT size");
    const one = await c.list(1);
    a.eq(one.size, ls[0].size, "LIST n agrees");
    const ul = await c.uidl();
    a.ok(ul.length === 2 && ul[0].uid !== ul[1].uid, "distinct UIDs");
    a.eq((await c.uidl(2)).uid, ul[1].uid, "UIDL n agrees");
    const m1 = td.decode(await c.retr(1));
    a.ok(m1.includes("Subject: first"), "headers");
    a.ok(m1.includes("\r\n.leading dot\r\n"), "dot-unstuffed: a body line starting with '.' comes back unchanged");
    const top = td.decode(await c.top(2, 3));
    a.ok(top.includes("Subject: second"), "TOP headers");
    a.eq((top.split("\r\n\r\n")[1] || "").split("\r\n").filter((x) => x === "line").length, 3, "TOP 3 limits the body to 3 lines");
    await c.close();
});

t.test("1 MiB message is byte-exact through SMTP and POP3", async (a) => {
    need(a);
    const c0 = plain();
    await c0.connect();
    const n0 = (await c0.stat()).count;
    for (let i = n0; i >= 1; i--) await c0.dele(i);
    await c0.close();
    const body = new Uint8Array(1024 * 1024);
    for (let i = 0; i < body.length; i++) body[i] = 33 + (i * 7919 % 93);
    for (let i = 70; i < body.length; i += 72) { body[i] = 13; body[i + 1] = 10; }
    for (let i = 72; i < body.length; i += 72 * 97) body[i] = 46;
    const head = te.encode("Subject: big\r\n\r\n");
    const msg = new Uint8Array(head.length + body.length);
    msg.set(head); msg.set(body, head.length);
    await smtpSend(msg);
    const c = plain();
    await c.connect();
    a.eq((await c.stat()).count, 1, "one message after cleanup");
    const got = await c.retr(1);
    const i0 = td.decode(got.subarray(0, 4096)).indexOf("\r\n\r\n") + 4;
    const gb = got.subarray(i0);
    const tail = gb.length === body.length + 2 && gb[body.length] === 13 && gb[body.length + 1] === 10;
    a.ok((gb.length === body.length || tail) && eqBytes(gb.subarray(0, body.length), body), "body bytes equal, plus the CRLF that ends the last line before the POP3 terminator: " + gb.length + " vs " + body.length);
    await c.close();
});

t.test("DELE + QUIT removes the message", async (a) => {
    need(a);
    await smtpSend("Subject: keep\r\n\r\nx");
    const c = plain();
    await c.connect();
    const n = (await c.stat()).count;
    a.ok(n >= 1, "has mail");
    await c.dele(1);
    await c.close();
    const e = plain();
    await e.connect();
    a.eq((await e.stat()).count, n - 1, "DELE + QUIT removed it");
    await e.close();
});

t.test("security against a real server: STLS required, cleartext refused, pinned CA, wrong password", async (a) => {
    need(a);
    await a.rejects(new Pop3Client({ host: "127.0.0.1", port: gm.pop3, user: "user", pass: "pencil", connectTimeoutMs: 10000 }).connect(), { code: "POP3_TLS" });
    await a.rejects(plain({ insecureAuth: false }).connect(), { code: "POP3_AUTH" });
    const ok = new Pop3Client({ host: "127.0.0.1", port: gm.pop3s, tls: "implicit", ca: gm.ca, servername: "localhost", user: "user", pass: "pencil", connectTimeoutMs: 10000 });
    await ok.connect();
    a.ok((await ok.stat()).count >= 0, "authenticated over TLS without insecureAuth");
    await ok.close();
    await a.rejects(new Pop3Client({ host: "127.0.0.1", port: gm.pop3s, tls: "implicit", servername: "localhost", user: "user", pass: "pencil", connectTimeoutMs: 10000 }).connect(), { code: "POP3_TLS" });
    await a.rejects(new Pop3Client({ host: "127.0.0.1", port: gm.pop3s, tls: "implicit", ca: gm.ca, servername: "wrong.example", user: "user", pass: "pencil", connectTimeoutMs: 10000 }).connect(), { code: "POP3_TLS" });
    await a.rejects(plain({ pass: "nope" }).connect(), { code: "POP3_AUTH" });
});

await t.run();

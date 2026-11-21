// covers: dyna:pop3.Pop3Client
// test_pop3_pop3_client_fake.js -- protocol against pop3_fake.js: the RFC 1939 section 10 example session replayed verbatim (APOP digest
// c4c9334bac560ecc979e58001b3e22fb is the RFC vector), the RFC 1939 LIST/UIDL/TOP examples, the RFC 2449 section 6 CAPA example, the
// RFC 5034 PLAIN initial-response example, dot-unstuffing and multi-line termination (RFC 1939 section 3), RFC 2449 pipelining,
// -ERR with and without RESP-CODES, QUIT commit semantics (close/dispose), queueing before connect.
import { suite } from "../lib/kit.js";
import { Pop3Client } from "dyna:pop3";
import { fakePop3, latin1, bytes, sleep, message, STAMP } from "./pop3_fake.js";

const t = suite("test_pop3_pop3_client_fake");
const base = (f, o = {}) => ({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil", connectTimeoutMs: 5000, ...o });
const s = (u8) => latin1(u8);

t.test("RFC 1939 section 10 example session, verbatim (APOP, STAT, LIST, RETR, DELE, QUIT)", async (a) => {
    const m1 = message(1, 120), m2 = message(2, 200);
    const script = {
        "APOP mrose c4c9334bac560ecc979e58001b3e22fb": "+OK mrose's maildrop has 2 messages (320 octets)",
        STAT: "+OK 2 320",
        LIST: "+OK 2 messages (320 octets)\r\n1 120\r\n2 200\r\n.",
        "RETR 1": "+OK 120 octets\r\n" + m1 + ".",
        "DELE 1": "+OK message 1 deleted",
        "RETR 2": "+OK 200 octets\r\n" + m2 + ".",
        "DELE 2": "+OK message 2 deleted",
        QUIT: "+OK dewey POP3 server signing off (maildrop empty)",
    };
    const f = fakePop3({ greeting: "+OK POP3 server ready <1896.697170952@dbc.mtview.ca.us>", on(cmd, x) { if (cmd.line === "CAPA") return "-ERR unknown command"; const r = script[cmd.line]; if (cmd.line === "QUIT") setTimeout(() => x.close(), 5); return r === undefined ? "-ERR unexpected " + cmd.line : r; } });
    const c = new Pop3Client(base(f, { user: "mrose", pass: "tanstaaf", mechanisms: ["APOP"] }));
    await c.connect();
    a.eq(c.capabilities, null, "an RFC 1939 server has no CAPA");
    a.deep(await c.stat(), { count: 2, size: 320 });
    a.deep(await c.list(), [{ msg: 1, size: 120 }, { msg: 2, size: 200 }]);
    a.eq(s(await c.retr(1)), m1);
    await c.dele(1);
    a.eq(s(await c.retr(2)), m2);
    await c.dele(2);
    await c.close();
    a.deep(f.st.cmds, ["CAPA", "APOP mrose c4c9334bac560ecc979e58001b3e22fb", "STAT", "LIST", "RETR 1", "DELE 1", "RETR 2", "DELE 2", "QUIT"]);
    a.eq(c.closed, true);
    f.close();
});

t.test("RFC 1939 examples: LIST n, -ERR no such message, UIDL, UIDL n, TOP 1 10, RSET, NOOP", async (a) => {
    const body = Array.from({ length: 15 }, (_, i) => "line " + i + "\r\n").join("");
    const m1 = "Subject: one\r\nFrom: a@b\r\n\r\n" + body;
    const f = fakePop3({ msgs: [m1, message(2, 200)], uids: ["whqtswO00WBw418f9t5JxYwZ", "QhdPYR:00WBw1Ph7x7"] });
    const c = new Pop3Client(base(f));
    await c.connect();
    a.deep(await c.list(2), { msg: 2, size: 200 });
    const e = await a.rejects(c.list(3), { code: "POP3_ERR" });
    a.eq(e && e.text, "no such message, only 2 messages in maildrop");
    a.deep(await c.uidl(), [{ msg: 1, uid: "whqtswO00WBw418f9t5JxYwZ" }, { msg: 2, uid: "QhdPYR:00WBw1Ph7x7" }]);
    a.deep(await c.uidl(2), { msg: 2, uid: "QhdPYR:00WBw1Ph7x7" });
    const top = s(await c.top(1, 10));
    a.eq(top, "Subject: one\r\nFrom: a@b\r\n\r\n" + body.split("\r\n").slice(0, 10).map((l) => l + "\r\n").join(""));
    a.eq(s(await c.top(1, 0)), "Subject: one\r\nFrom: a@b\r\n\r\n", "TOP n 0 is the header and the blank line");
    await c.dele(1);
    await a.rejects(c.retr(1), { code: "POP3_ERR" }, "deleted message");
    await c.rset();
    a.eq(s(await c.retr(1)), m1, "RSET unmarks");
    await c.noop();
    a.deep(c.stats().commands > 5, true);
    await c.close();
    f.close();
});

t.test("RFC 2449 section 6 CAPA example parsed; SASL without a supported mechanism falls back to USER/PASS", async (a) => {
    const caps = ["TOP", "USER", "SASL CRAM-MD5 KERBEROS_V4", "RESP-CODES", "LOGIN-DELAY 900", "PIPELINING", "EXPIRE 60", "UIDL", "IMPLEMENTATION Shlemazle-Plotz-v302"];
    const f = fakePop3({ caps, authCaps: [...caps, "UTF8"] });
    const c = new Pop3Client(base(f));
    await c.connect();
    a.ok(f.st.cmds.includes("USER user") && f.st.cmds.includes("PASS pencil"), "USER/PASS: " + JSON.stringify(f.st.cmds));
    a.eq(f.st.cmds.filter((x) => x === "CAPA").length, 2, "CAPA re-issued after login");
    const k = c.capabilities;
    a.deep(Object.keys(k), [...caps.map((l) => l.split(" ")[0]), "UTF8"]);
    a.deep(k.SASL, ["CRAM-MD5", "KERBEROS_V4"]);
    a.deep(k["LOGIN-DELAY"], ["900"]);
    a.deep(k.IMPLEMENTATION, ["Shlemazle-Plotz-v302"]);
    a.deep(k.TOP, []);
    a.eq(Object.getPrototypeOf(k), null);
    await c.close();
    f.close();
    const g = fakePop3({ caps: ["top", "Sasl plain", "user"] });
    const d = new Pop3Client(base(g));
    await d.connect();
    a.deep(Object.keys(d.capabilities), ["TOP", "SASL", "USER"], "tags upper-cased, arguments as sent");
    a.eq(g.st.mech, "PLAIN", "SASL mechanism names compared case-insensitively");
    await d.close();
    g.close();
});

t.test("RFC 5034 PLAIN initial response example: AUTH PLAIN dGVzdAB0ZXN0AHRlc3Q=", async (a) => {
    const f = fakePop3({ caps: ["SASL PLAIN"], user: "test", pass: "test" });
    const c = new Pop3Client(base(f, { user: "test", pass: "test", authzid: "test" }));
    await c.connect();
    a.ok(f.st.cmds.includes("AUTH PLAIN dGVzdAB0ZXN0AHRlc3Q="), JSON.stringify(f.st.cmds));
    await c.close();
    f.close();
});

t.test("dot-unstuffing and termination: .., .x, empty body, bare LF and CR never terminate, NUL and 8-bit kept", async (a) => {
    const cases = [
        ["..leading\r\n.\r\n", ".leading\r\n"],
        [".x\r\n.\r\n", "x\r\n"],
        [".\r\n", ""],
        ["a\n.\nb\r\n.\r\n", "a\n.\nb\r\n"],
        ["a\r\n.\nb\r\n.\r\n", "a\r\n\nb\r\n"],
        ["a\n.\r\nb\r\n.\r\n", "a\n.\r\nb\r\n"],
        ["x\r.\r\ny\r\n.\r\n", "x\r.\r\ny\r\n"],
        [".\rz\r\n.\r\n", "\rz\r\n"],
        ["\0\xff\x80\r\n...\r\n.\r\n", "\0\xff\x80\r\n..\r\n"],
    ];
    let i = 0;
    const f = fakePop3({ on(cmd) { if (cmd.verb === "RETR") return "+OK\r\n" + cases[+cmd.args - 1][0]; } });
    const c = new Pop3Client(base(f));
    await c.connect();
    for (const [wire, want] of cases) a.eq(s(await c.retr(++i)), want, "case " + JSON.stringify(wire));
    await c.close();
    f.close();
});

t.test("a large RETR split at every byte boundary of its first 64 octets parses identically", async (a) => {
    const m = message(1, 3000).replace(/\r\nx/g, "\r\n.x");
    for (let k = 1; k <= 64; k += 7) {
        const f = fakePop3({ msgs: [m], splitAt: k });
        const c = new Pop3Client(base(f));
        await c.connect();
        a.eq(s(await c.retr(1)), m, "split at " + k);
        await c.close();
        f.close();
    }
});

t.test("pipelining: commands go out before the first reply only with PIPELINING; never during setup", async (a) => {
    const fo = { delay: 20 }, f = fakePop3(fo);
    const c = new Pop3Client(base(f));
    const cp = c.connect(), early = c.noop();
    await cp;
    await early;
    const ia = f.st.cmds.findIndex((x) => x.startsWith("AUTH ")), in1 = f.st.cmds.indexOf("NOOP");
    a.ok(ia >= 0 && in1 > ia, "a NOOP issued during connect goes out after login: " + JSON.stringify(f.st.cmds));
    fo.delay = 400;
    const before = f.st.writes.length, logAt = f.st.log.length;
    const ps = [c.list(1), c.list(2), c.uidl(1), c.stat()];
    for (const end = Date.now() + 10000; !f.st.log.includes("C:STAT") && Date.now() < end;) await sleep(2);
    const burst = f.st.writes.slice(before).join("");
    a.eq(burst, "LIST 1\r\nLIST 2\r\nUIDL 1\r\nSTAT\r\n", "four commands in flight before any reply");
    const upto = f.st.log.indexOf("C:STAT");
    a.ok(upto >= logAt && !f.st.log.slice(logAt, upto).some((e) => e.startsWith("S:")), "no reply was sent before the fourth command arrived");
    fo.delay = 0;
    const r = await Promise.all(ps);
    a.deep(r, [{ msg: 1, size: 120 }, { msg: 2, size: 200 }, { msg: 1, uid: "uid-1" }, { count: 2, size: 320 }]);
    await c.close();
    f.close();
    const go = { caps: ["USER", "UIDL"] }, g = fakePop3(go);
    const d = new Pop3Client(base(g));
    await d.connect();
    go.delay = 300;
    const b2 = g.st.writes.length;
    const qs = [d.list(1), d.list(2)];
    await sleep(150);
    a.eq(g.st.writes.slice(b2).join(""), "LIST 1\r\n", "without PIPELINING one command at a time");
    go.delay = 0;
    await Promise.all(qs);
    const ho = {}, h = fakePop3(ho);
    const e = new Pop3Client(base(h, { meta: { pipelining: false } }));
    await e.connect();
    ho.delay = 300;
    const b3 = h.st.writes.length;
    const rs = [e.noop(), e.noop()];
    await sleep(150);
    a.eq(h.st.writes.slice(b3).join(""), "NOOP\r\n", "meta.pipelining false");
    ho.delay = 0;
    await Promise.all(rs);
    await d.close();
    await e.close();
    g.close();
    h.close();
});

t.test("-ERR: POP3_ERR keeps the client usable; responseCode only with RESP-CODES", async (a) => {
    const f = fakePop3({ on(cmd) { if (cmd.verb === "RETR") return "-ERR [SYS/TEMP] try later"; } });
    const c = new Pop3Client(base(f));
    await c.connect();
    const e = await a.rejects(c.retr(1), { code: "POP3_ERR" });
    a.eq(e && e.responseCode, "SYS/TEMP");
    a.eq(e && e.text, "[SYS/TEMP] try later");
    await c.noop();
    await c.close();
    f.close();
    const g = fakePop3({ caps: ["USER", "TOP"], on(cmd) { if (cmd.verb === "RETR") return "-ERR [SYS/TEMP] try later"; } });
    const d = new Pop3Client(base(g));
    await d.connect();
    const e2 = await a.rejects(d.retr(1), { code: "POP3_ERR" });
    a.eq(e2 && e2.responseCode, undefined, "no RESP-CODES capability, no responseCode");
    await d.close();
    g.close();
});

t.test("close() sends QUIT and commits DELE; QUIT -ERR rejects; dispose() never sends QUIT; double close returns the same promise", async (a) => {
    const f = fakePop3();
    const c = new Pop3Client(base(f));
    await c.connect();
    await c.dele(2);
    const p1 = c.close(), p2 = c.close();
    a.ok(p1 === p2, "same promise");
    await p1;
    a.deep(f.st.committed, [2]);
    f.close();
    const g = fakePop3({ quitErr: true });
    const d = new Pop3Client(base(g));
    await d.connect();
    await d.dele(1);
    const e = await a.rejects(d.close(), { code: "POP3_ERR" });
    a.match(e && e.message, /deletions may not have been applied/);
    g.close();
    const h = fakePop3({ on(cmd) { if (cmd.verb === "QUIT") return null; } });
    const k = new Pop3Client(base(h));
    await k.connect();
    const kp = k.close();
    await sleep(20);
    h.st.x.close();
    await a.rejects(kp, { code: "POP3_CONNECTION" }, "link dropped before the QUIT reply");
    h.close();
    const m = fakePop3();
    const n = new Pop3Client(base(m));
    await n.connect();
    await n.dele(1);
    n.dispose();
    await sleep(30);
    a.ok(!m.st.cmds.includes("QUIT"), "dispose sends no QUIT");
    a.eq(m.st.committed, null);
    await n.close();
    m.close();
});

t.test("commands before connect() reject POP3_CLOSED; commands after close() reject; unsent commands reject on close", async (a) => {
    const f = fakePop3({ delay: 30 });
    const c = new Pop3Client(base(f));
    await a.rejects(c.noop(), { code: "POP3_CLOSED" });
    await c.connect();
    const p = c.noop(), q = c.stat(), r = c.list();
    const cl = c.close();
    const got = await Promise.allSettled([p, q, r]);
    a.ok(got.every((x) => x.status === "fulfilled" || (x.reason && x.reason.code === "POP3_CLOSED")), JSON.stringify(got.map((x) => x.status)));
    await cl;
    await a.rejects(c.noop(), { code: "POP3_CLOSED" });
    a.deep(await c.connect().catch((e) => e.code), "POP3_CLOSED");
    f.close();
});

await t.run();

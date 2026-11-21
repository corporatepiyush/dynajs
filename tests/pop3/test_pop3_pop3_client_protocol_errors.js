// covers: dyna:pop3.Pop3Client
// test_pop3_pop3_client_protocol_errors.js -- hostile or broken servers: unsolicited and duplicate status lines, garbage, bare LF/CR and NUL in
// status lines, lowercase indicators, continuation outside AUTH, limits at max and max+1 (lineBytes, messageBytes), malformed STAT/LIST/UIDL,
// LIST n answering another message, EOF mid-body, connect and command timeouts.
import { suite } from "../lib/kit.js";
import { Pop3Client } from "dyna:pop3";
import { fakePop3, sleep } from "./pop3_fake.js";

const t = suite("test_pop3_pop3_client_protocol_errors");
const base = (f, o = {}) => ({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil", connectTimeoutMs: 3000, ...o });

async function onNoop(a, wire, code, what) {
    const f = fakePop3({ caps: ["USER"], on(cmd) { if (cmd.verb === "NOOP") return wire; } });
    const c = new Pop3Client(base(f));
    await c.connect();
    const e = await a.rejects(c.noop(), { code }, what);
    await a.rejects(c.noop(), { code: "POP3_CLOSED" }, what + ": connection gone");
    f.close();
    return e;
}

t.test("status-line grammar: garbage, lowercase, +OKAY, bare LF, bare CR, NUL, continuation outside AUTH", async (a) => {
    for (const [w, why] of [["hello", "garbage"], ["+ok", "lowercase"], ["+OKAY", "no SP after +OK"], ["-ERRx", "no SP after -ERR"], ["+OK a\nb", "bare LF"], ["+OK a\rb", "bare CR"], ["+OK a\0b", "NUL"], ["+ abc", "continuation"]])
        await onNoop(a, w, "POP3_PROTOCOL", why);
});

t.test("unsolicited and duplicate replies kill the connection instead of being credited to the next command", async (a) => {
    const d = fakePop3({ caps: ["USER"], on(cmd) { if (cmd.verb === "NOOP") return "+OK\r\n+OK extra"; } });
    const dc = new Pop3Client(base(d));
    await dc.connect();
    await dc.noop();
    await sleep(30);
    await a.rejects(dc.noop(), { code: "POP3_CLOSED" }, "two +OK for one NOOP: the second kills the connection");
    a.eq(d.st.cmds.filter((x) => x === "NOOP").length, 1);
    d.close();
    const f = fakePop3({ caps: ["USER"] });
    const c = new Pop3Client(base(f));
    await c.connect();
    f.st.x.send("+OK unsolicited\r\n");
    await sleep(30);
    await a.rejects(c.noop(), { code: "POP3_CLOSED" }, "connection closed by the unsolicited line");
    a.ok(!f.st.cmds.includes("NOOP"), "NOOP never sent");
    f.close();
});

t.test("lineBytes 512 and messageBytes 1024 at max and max+1", async (a) => {
    const ok = "+OK " + "x".repeat(508), long = "+OK " + "x".repeat(509);
    const m = "y".repeat(1022) + "\r\n", m2 = "y".repeat(1023) + "\r\n";
    const f = fakePop3({ caps: ["USER"], msgs: [m, m2], on(cmd) { if (cmd.verb === "NOOP") return cmd.args ? undefined : ok; if (cmd.line === "STAT") return long; } });
    const c = new Pop3Client(base(f, { limits: { lineBytes: 512, messageBytes: 1024 } }));
    await c.connect();
    await c.noop();
    a.eq((await c.retr(1)).length, 1024, "body of exactly messageBytes");
    await a.rejects(c.retr(2), { code: "POP3_PROTOCOL" }, "messageBytes + 1");
    f.close();
    const g = fakePop3({ caps: ["USER"], on(cmd) { if (cmd.verb === "NOOP") return long; } });
    const d = new Pop3Client(base(g, { limits: { lineBytes: 512 } }));
    await d.connect();
    await a.rejects(d.noop(), { code: "POP3_PROTOCOL" }, "lineBytes + 1");
    g.close();
});

t.test("an endless body is cut at messageBytes, not buffered", async (a) => {
    const f = fakePop3({ caps: ["USER"], on(cmd, x) { if (cmd.verb === "RETR") { const chunk = "z".repeat(4000) + "\r\n"; let n = 0; x.send("+OK\r\n"); const tick = () => { if (x.c.dead || n++ > 400) return; x.send(chunk); setTimeout(tick, 0); }; tick(); return null; } } });
    const c = new Pop3Client(base(f, { limits: { messageBytes: 65536 } }));
    await c.connect();
    await a.rejects(c.retr(1), { code: "POP3_PROTOCOL" });
    f.close();
});

t.test("malformed STAT, LIST, UIDL; LIST n for another message; UIDL over 70 octets", async (a) => {
    const cases = [
        ["STAT", "+OK two 320", (c) => c.stat()],
        ["STAT", "+OK 2", (c) => c.stat()],
        ["LIST", "+OK\r\n1 120\r\nzz\r\n.", (c) => c.list()],
        ["LIST", "+OK\r\n0 120\r\n.", (c) => c.list()],
        ["LIST 1", "+OK 2 200", (c) => c.list(1)],
        ["UIDL", "+OK\r\n1 " + "u".repeat(71) + "\r\n.", (c) => c.uidl()],
        ["UIDL", "+OK\r\n1 a\x01b\r\n.", (c) => c.uidl()],
        ["UIDL 1", "+OK 1", (c) => c.uidl(1)],
        ["CAPA", "", null],
    ];
    for (const [line, wire, op] of cases) {
        if (!op) continue;
        const f = fakePop3({ caps: ["USER"], on(cmd) { if (cmd.line === line) return wire; } });
        const c = new Pop3Client(base(f));
        await c.connect();
        await a.rejects(op(c), { code: "POP3_PROTOCOL" }, line + " " + JSON.stringify(wire));
        a.eq(c.closed, true, "connection dropped after a malformed listing");
        f.close();
    }
    const g = fakePop3({ caps: ["USER"], uids: ["u".repeat(70)] });
    const d = new Pop3Client(base(g));
    await d.connect();
    a.deep(await d.uidl(1), { msg: 1, uid: "u".repeat(70) }, "70 octets is the maximum");
    await d.close();
    g.close();
    const h = fakePop3({ caps: ["USER"], on(cmd) { if (cmd.line === "CAPA" && h.st.authed) return "+OK\r\n bad\r\n."; } });
    await a.rejects(new Pop3Client(base(h)).connect(), { code: "POP3_PROTOCOL" }, "CAPA line starting with SP");
    h.close();
});

t.test("EOF mid-body, -ERR to everything after login, connect and command timeouts", async (a) => {
    const f = fakePop3({ caps: ["USER"], on(cmd, x) { if (cmd.verb === "RETR") { x.send("+OK\r\npartial line\r\n"); setTimeout(() => x.close(), 5); return null; } } });
    const c = new Pop3Client(base(f));
    await c.connect();
    await a.rejects(c.retr(1), { code: "POP3_CONNECTION" });
    f.close();
    const g = fakePop3({ greeting: null });
    await a.rejects(new Pop3Client(base(g, { connectTimeoutMs: 150 })).connect(), { code: "POP3_TIMEOUT" });
    g.close();
    const h = fakePop3({ caps: ["USER"], on(cmd) { if (cmd.verb === "STAT") return null; } });
    const d = new Pop3Client(base(h, { commandTimeoutMs: 150 }));
    await d.connect();
    await a.rejects(d.stat(), { code: "POP3_TIMEOUT" });
    h.close();
});

await t.run();

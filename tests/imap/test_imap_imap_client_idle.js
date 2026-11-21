// flags: --test-hooks
// covers: dyna:imap.ImapClient.idle
// test_imap_imap_client_idle.js -- IDLE (RFC 2177, RFC 9051 6.3.13) against imap_fake.js.
// Oracles: idle = "IDLE" CRLF "DONE"; the server answers "+" then streams untagged data; DONE ends it with a tagged OK.
// Contract: idle() starts once the queue drains and resolves at "+"; a later command sends DONE, runs, IDLE resumes;
// refresh every idleRefreshMs with commandTimeoutMs suspended; a server ending IDLE unasked or without "+" is IMAP_PROTOCOL.
import { suite } from "../lib/kit.js";
import { ImapClient } from "dyna:imap";
import { fakeImap, sleep, CAPS } from "./imap_fake.js";

const t = suite("test_imap_imap_client_idle");
const client = (f, o = {}) => new ImapClient({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil", commandTimeoutMs: 5000, connectTimeoutMs: 5000, ...o });
const verbs = (f) => f.st.cmds.map((x) => x.split(" ").slice(1, 2)[0] || x);
const waitFor = async (fn, ms = 3000) => { for (let i = 0; i < ms / 5 && !fn(); i++) await sleep(5); return fn(); };
const gcStorm = () => { gc(); for (const ms of [0, 2, 5, 10, 20, 40]) setTimeout(() => gc(), ms); };
const TMO = { timeoutMs: 15000 };

t.test("idle streams EXISTS/EXPUNGE/FETCH to onEvent; done() sends DONE and ended resolves", async (a) => {
    const f = fakeImap({ onIdle(x) { x.send("* 19 EXISTS\r\n* 3 EXPUNGE\r\n* 2 FETCH (FLAGS (\\Seen))\r\n"); } });
    const c = client(f);
    const ev = [];
    c.onEvent = (e) => ev.push(e.type === "fetch" ? "fetch:" + e.message.seq : e.type + ":" + (e.count ?? e.seq));
    await c.connect();
    await c.select("INBOX");
    const h = await c.idle();
    a.eq(typeof h.done, "function");
    a.eq(h.active, true, "active after +");
    await waitFor(() => ev.length >= 3);
    a.deep(ev, ["exists:19", "expunge:3", "fetch:2"], "events in wire order");
    a.eq(c.selected.exists, 18, "EXISTS 19 then EXPUNGE: 18");
    const p = h.done();
    a.eq(p, h.ended, "done() returns ended");
    a.eq(await p, undefined);
    a.eq(h.active, false);
    a.ok(f.st.cmds.includes("DONE"), "DONE on the wire");
    a.eq(f.st.idleBad || 0, 0, "nothing else sent while idling");
    a.eq(await h.done(), undefined, "done() twice is harmless");
    await c.noop();
    a.eq(f.st.idles, 1, "no IDLE after done()");
    await c.close();
    f.close();
}, TMO);

t.test("a command during IDLE sends DONE, runs, then IDLE resumes; the same promise for a second idle()", async (a) => {
    const f = fakeImap({});
    const c = client(f);
    await c.connect();
    const p1 = c.idle(), p2 = c.idle();
    a.eq(p1, p2, "second idle() while active returns the same promise");
    const h = await p1;
    const st = await c.status("INBOX", ["messages"]);
    a.ok(st && typeof st === "object");
    await waitFor(() => f.st.idles === 2);
    const w = f.st.cmds.slice(-4);
    a.ok(/ IDLE$/.test(w[0]) && w[1] === "DONE" && / STATUS /.test(w[2]) && / IDLE$/.test(w[3]), "IDLE, DONE, STATUS, IDLE: " + JSON.stringify(w));
    a.eq(h.active, true, "same session after the resume");
    await Promise.all([c.noop(), c.noop(), c.noop()]);
    await waitFor(() => f.st.idles === 3);
    a.eq(f.st.idles, 3, "three pipelined NOOPs: one DONE, one resume");
    await h.done();
    const h2 = await c.idle();
    a.ok(h2 !== h, "a new session after done()");
    await h2.done();
    await c.close();
    f.close();
}, TMO);

t.test("idleRefreshMs re-issues IDLE and commandTimeoutMs does not apply while idling", async (a) => {
    const f = fakeImap({});
    const c = client(f, { idleRefreshMs: 1000, commandTimeoutMs: 300 });
    await c.connect();
    const h = await c.idle();
    await waitFor(() => f.st.idles >= 3, 15000);
    a.ok(f.st.idles >= 3, "refreshed at least twice: " + f.st.idles);
    a.eq(h.active, true, "no IMAP_TIMEOUT while idling");
    await h.done();
    await c.noop();
    await c.close();
    f.close();
}, TMO);

t.test("DONE after an IDLE longer than commandTimeoutMs gets a fresh deadline: a slow tagged reply is not IMAP_TIMEOUT", async (a) => {
    const f = fakeImap({
        onIdle(x) { x.myTag = x.idleTag; },
        onDone(x) { const tg = x.myTag; setTimeout(() => x.send(tg + " OK IDLE terminated\r\n"), 600); return null; },
    });
    const c = client(f, { idleRefreshMs: 2000, commandTimeoutMs: 1000 });
    await c.connect();
    const h = await c.idle();
    a.ok(await waitFor(() => f.st.idles >= 2, 15000), "re-issued: " + f.st.idles);
    const t2 = Date.now();
    a.eq(h.active, true, "the refresh DONE answered after 600 ms of a 1000 ms deadline");
    while (Date.now() < t2 + 1300) await sleep(5);
    await h.done();
    a.eq(h.active, false);
    await c.close();
    f.close();
}, TMO);

t.test("capability gate: rev1 without IDLE is IMAP_LOCAL, rev1 with IDLE and rev2 work", async (a) => {
    const f = fakeImap({ caps: "IMAP4rev1 AUTH=PLAIN" });
    const c = client(f);
    await c.connect();
    const e = await a.rejects(c.idle(), { code: "IMAP_LOCAL" });
    a.match(e.message, /IDLE/);
    a.eq(f.st.idles || 0, 0, "nothing sent");
    await c.noop();
    await c.close();
    f.close();
    for (const caps of ["IMAP4rev1 AUTH=PLAIN IDLE", "IMAP4rev2 AUTH=PLAIN"]) {
        const g = fakeImap({ caps });
        const d = client(g);
        await d.connect();
        await (await d.idle()).done();
        a.eq(g.st.idles, 1, caps);
        await d.close();
        g.close();
    }
});

t.test("IDLE refused (NO/BAD) rejects idle() IMAP_NO / IMAP_BAD and the client stays usable", async (a) => {
    for (const [r, code] of [["$T NO [LIMIT] busy", "IMAP_NO"], ["$T BAD no", "IMAP_BAD"]]) {
        const f = fakeImap({ on(cmd) { if (cmd.verb === "IDLE") return r; } });
        const c = client(f);
        await c.connect();
        await a.rejects(c.idle(), { code }, r);
        await c.noop();
        a.eq(f.st.cmds.filter((x) => / IDLE$/.test(x)).length, 1, "no retry loop");
        await c.close();
        f.close();
    }
});

t.test("server ends IDLE unasked, or completes it without +: IMAP_PROTOCOL, no spin", async (a) => {
    const f = fakeImap({ onIdle(x) { const tg = x.idleTag; x.idleTag = null; x.send(tg + " OK done early\r\n"); } });
    const c = client(f);
    await c.connect();
    const h = await c.idle().catch((e) => e);
    if (h && h.ended) await a.rejects(h.ended, { code: "IMAP_PROTOCOL" }, "unasked end");
    else a.eq(h && h.code, "IMAP_PROTOCOL", "unasked end before resolve");
    await sleep(50);
    a.eq(f.st.idles, 1, "no re-IDLE loop");
    c.dispose();
    f.close();
    const g = fakeImap({ on(cmd) { if (cmd.verb === "IDLE") return "$T OK idle done"; } });
    const d = client(g);
    await d.connect();
    await a.rejects(d.idle(), { code: "IMAP_PROTOCOL" }, "OK without +");
    await sleep(50);
    a.eq(g.st.cmds.filter((x) => / IDLE$/.test(x)).length, 1, "no re-IDLE loop");
    d.dispose();
    g.close();
});

t.test("close() during IDLE sends DONE then LOGOUT and ended resolves; dispose() rejects IMAP_CLOSED; a drop rejects", async (a) => {
    const f = fakeImap({});
    const c = client(f);
    await c.connect();
    const h = await c.idle();
    await c.close();
    a.eq(await h.ended, undefined, "close ends normally");
    const w = f.st.cmds.slice(-2);
    a.eq(w[0], "DONE");
    a.match(w[1], / LOGOUT$/);
    f.close();
    const g = fakeImap({});
    const d = client(g);
    await d.connect();
    const h2 = await d.idle();
    d.dispose();
    await a.rejects(h2.ended, { code: "IMAP_CLOSED" }, "dispose");
    a.eq(h2.active, false);
    a.throws(() => d.idle(), TypeError, "idle after dispose: closed native resource");
    g.close();
    const k = fakeImap({ onIdle(x) { setTimeout(() => x.close(), 5); } });
    const e = client(k);
    await e.connect();
    const h3 = await e.idle();
    const err = await h3.ended.then(() => null, (x) => x);
    a.ok(err && /^IMAP_(CONNECTION|CLOSED)$/.test(err.code), "drop rejects: " + (err && err.code));
    k.close();
}, TMO);

t.test("close() before + arrives: idle() rejects or resolves inactive, no hang", async (a) => {
    const f = fakeImap({ on(cmd, x) { if (cmd.verb === "IDLE") { x.idleTag = cmd.tag; setTimeout(() => x.send("+ idling\r\n"), 80); return null; } } });
    const c = client(f);
    await c.connect();
    const p = c.idle();
    await sleep(10);
    const cp = c.close();
    const r = await p.then((h) => h.ended.then(() => "ended"), (e) => e.code);
    a.ok(r === "ended" || r === "IMAP_CLOSED", "settled: " + r);
    await cp;
    f.close();
}, TMO);

t.test("idle() before connect rejects IMAP_CLOSED; during connect it waits for the post-login capabilities", async (a) => {
    const f = fakeImap({ caps: "IMAP4rev1 AUTH=PLAIN", authCaps: "IMAP4rev1 IDLE" });
    const c = client(f);
    await a.rejects(c.idle(), { code: "IMAP_CLOSED" });
    const cp = c.connect();
    const ip = c.idle();
    await cp;
    const h = await ip;
    a.eq(h.active, true, "IDLE from the post-auth set");
    await h.done();
    await c.close();
    f.close();
});

t.test("timeouts: no + within commandTimeoutMs, and no tagged reply after DONE, are IMAP_TIMEOUT", async (a) => {
    const f = fakeImap({ on(cmd) { if (cmd.verb === "IDLE") return null; } });
    const c = client(f, { commandTimeoutMs: 200 });
    await c.connect();
    await a.rejects(c.idle(), { code: "IMAP_TIMEOUT" }, "before +");
    f.close();
    const g = fakeImap({ onDone() { return null; } });
    const d = client(g, { commandTimeoutMs: 200 });
    await d.connect();
    const h = await d.idle();
    await a.rejects(h.done(), { code: "IMAP_TIMEOUT" }, "after DONE");
    g.close();
}, TMO);

t.test("a throwing onEvent during IDLE is ignored; a dropped client and handle keep idling across GC", async (a) => {
    const f = fakeImap({ onIdle(x) { setTimeout(() => x.send("* 20 EXISTS\r\n"), 30); } });
    let got = 0;
    const hold = await (async () => {
        const c = client(f);
        c.onEvent = (e) => { got++; throw new Error("hostile"); };
        await c.connect();
        const h = await c.idle();
        gcStorm();
        return { ended: h.ended };
    })();
    gcStorm();
    await waitFor(() => got >= 1);
    a.eq(got, 1, "event delivered to a dropped client");
    f.st.c.x.close();
    f.close();
    const err = await hold.ended.then(() => null, (e) => e);
    a.ok(err && /^IMAP_(CONNECTION|CLOSED)$/.test(err.code), "server gone: " + (err && err.code));
}, TMO);

t.test("argument and receiver edges", async (a) => {
    const f = fakeImap({});
    for (const v of [999, 1740001, 0, -1, 1.5, NaN]) a.throws(() => client(f, { idleRefreshMs: v }), RangeError, "idleRefreshMs " + v);
    for (const v of [1000, 1740000]) a.ok(client(f, { idleRefreshMs: v }), "idleRefreshMs " + v);
    a.throws(() => ImapClient.prototype.idle.call({}), TypeError);
    const c = client(f);
    await c.connect();
    const h = await c.idle();
    const P = Object.getPrototypeOf(h);
    a.throws(() => P.done.call({}), TypeError);
    a.throws(() => Object.getOwnPropertyDescriptor(P, "ended").get.call(c), TypeError);
    a.throws(() => Object.getOwnPropertyDescriptor(P, "active").get.call(1), TypeError);
    a.eq(typeof h.done(), "object");
    await h.ended;
    await c.close();
    f.close();
});

await t.run();

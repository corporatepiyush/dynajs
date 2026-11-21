// flags: --test-hooks
// covers: dyna:imap.ImapClient.onEvent -- unsolicited data (RFC 9051 7.4.1 EXPUNGE, 7.3.1 EXISTS, 7.5.2 FETCH) as events
// "fetch" fires for a FETCH no in-flight fetch() claims (NOOP, non-silent STORE, a seq outside the set, a UID FETCH reply
// without UID); EXISTS during SELECT is folded into the result; EXPUNGE reaches both expunge() and the handler. A throwing
// handler is ignored; handlers that close(), dispose(), swap onEvent or force GC mid-dispatch leave the client consistent.
import { suite } from "../lib/kit.js";
import { ImapClient } from "dyna:imap";
import { fakeImap, sleep } from "./imap_fake.js";

const t = suite("test_imap_imap_client_on_event");
const dec = new TextDecoder();
const client = (f, o = {}) => new ImapClient({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil", commandTimeoutMs: 5000, connectTimeoutMs: 5000, ...o });
const collect = async (it) => { const out = []; for await (const m of it) out.push(m); return out; };

t.test("fetch events: unsolicited FETCH during NOOP carries flags, uid, modseq and section<origin> keys", async (a) => {
    const f = fakeImap({ on(cmd) { if (cmd.verb === "NOOP") return "* 3 FETCH (FLAGS (\\Seen))\r\n* 4 FETCH (UID 9 FLAGS () MODSEQ (12))\r\n* 5 FETCH (BODY[1]<7> {2}\r\nab)\r\n$T OK done"; } });
    const c = client(f);
    const ev = [];
    c.onEvent = (e) => ev.push(e);
    await c.connect();
    await c.noop();
    a.deep(ev.map((e) => e.type), ["fetch", "fetch", "fetch"]);
    a.eq(ev[0].message.seq, 3);
    a.deep(ev[0].message.flags, ["\\Seen"]);
    a.eq(ev[1].message.uid, 9);
    a.deep(ev[1].message.flags, []);
    a.eq(ev[1].message.modseq, 12n);
    a.eq(dec.decode(ev[2].message.sections["1<7>"]), "ab");
    await c.close();
    f.close();
});

t.test("fetch events: non-silent STORE replies, a seq outside an in-flight FETCH, a UID FETCH reply without UID", async (a) => {
    const f = fakeImap({
        on(cmd) {
            if (cmd.verb === "STORE") return "* 1 FETCH (FLAGS (\\Seen \\Flagged))\r\n$T OK stored";
            if (cmd.verb === "FETCH") return "* 1 FETCH (FLAGS ())\r\n* 5 FETCH (FLAGS (\\Deleted))\r\n* 2 FETCH (FLAGS ())\r\n$T OK done";
            if (cmd.verb === "UID FETCH") return "* 3 FETCH (FLAGS (\\Seen))\r\n* 4 FETCH (UID 7 FLAGS ())\r\n$T OK done";
        },
    });
    const c = client(f);
    const ev = [];
    c.onEvent = (e) => ev.push(e);
    await c.connect();
    const st = await c.store(1, "add", ["\\Flagged"]);
    a.eq(st.modified.length, 0);
    a.eq(ev.length, 1);
    a.deep(ev[0].message.flags, ["\\Seen", "\\Flagged"], "STORE echo is an event");
    ev.length = 0;
    const ms = await collect(c.fetch("1:2", { flags: true }));
    a.deep(ms.map((m) => m.seq), [1, 2], "in-set messages go to the iterator");
    a.deep(ev.map((e) => e.message.seq), [5], "seq 5 is outside 1:2: an event");
    ev.length = 0;
    const us = await collect(c.fetch(7, { uid: true, flags: true }));
    a.deep(us.map((m) => m.uid), [7]);
    a.deep(ev.map((e) => e.message.seq), [3], "a reply without UID is not claimed by UID FETCH");
    await c.close();
    f.close();
});

t.test("exists/expunge: EXISTS folded into SELECT, later EXISTS and EXPUNGE are events; expunge() result and events agree", async (a) => {
    const f = fakeImap({
        on(cmd) {
            if (cmd.verb === "NOOP") return "* 20 EXISTS\r\n$T OK done";
            if (cmd.verb === "EXPUNGE") return "* 3 EXPUNGE\r\n* 3 EXPUNGE\r\n* 7 EXPUNGE\r\n$T OK done";
        },
    });
    const c = client(f);
    const ev = [];
    c.onEvent = (e) => ev.push(e);
    await c.connect();
    const s = await c.select("INBOX");
    a.eq(s.exists, 18);
    a.deep(ev, [], "no exists event for the SELECT reply");
    await c.noop();
    a.deep(ev, [{ type: "exists", count: 20 }]);
    a.eq(c.selected.exists, 20);
    ev.length = 0;
    const x = await c.expunge();
    a.deep([...x], [3, 3, 7]);
    a.deep(ev, [{ type: "expunge", seq: 3 }, { type: "expunge", seq: 3 }, { type: "expunge", seq: 7 }]);
    a.eq(c.selected.exists, 17);
    await c.close();
    f.close();
});

t.test("handler edges: throwing, non-function setter, null mid-stream, swapped handler, GC inside the handler", async (a) => {
    const f = fakeImap({ on(cmd) { if (cmd.verb === "NOOP") return "* 1 EXISTS\r\n* 2 EXISTS\r\n* 3 EXISTS\r\n* 4 EXISTS\r\n$T OK done"; } });
    const c = client(f);
    await c.connect();
    a.eq(c.onEvent, null);
    for (const bad of [1, "x", {}, true, Symbol("s"), 1n]) a.throws(() => { c.onEvent = bad; }, TypeError, "onEvent = " + typeof bad);
    let n = 0;
    c.onEvent = () => { n++; throw new Error("boom"); };
    await c.noop();
    a.eq(n, 4, "a throwing handler sees every event");
    const seen = [];
    const second = (e) => seen.push("b" + e.count);
    c.onEvent = (e) => { seen.push("a" + e.count); if (e.count === 2) c.onEvent = second; };
    await c.noop();
    a.deep(seen, ["a1", "a2", "b3", "b4"], "a handler swapped mid-dispatch applies to the next event");
    a.eq(c.onEvent, second);
    seen.length = 0;
    c.onEvent = (e) => { seen.push(e.count); if (e.count === 2) c.onEvent = null; };
    await c.noop();
    a.deep(seen, [1, 2]);
    a.eq(c.onEvent, null);
    let g = 0;
    c.onEvent = (e) => { gc(); g += e.count; return new Proxy({}, { get() { throw new Error("trap"); } }); };
    await c.noop();
    a.eq(g, 10, "GC and a hostile return value inside the handler");
    await c.close();
    f.close();
});

t.test("reentrancy: close() and dispose() from inside the handler", async (a) => {
    const f = fakeImap({ on(cmd) { if (cmd.verb === "NOOP") return "* 1 EXISTS\r\n* 2 EXISTS\r\n$T OK done"; } });
    const c = client(f);
    await c.connect();
    let cp = null, later = null, k = 0;
    c.onEvent = () => { k++; if (!cp) { cp = c.close(); later = c.noop().then(() => "ok", (e) => e.code); } };
    const p = c.noop().then(() => "ok", (e) => e.code);
    const r = await p;
    a.ok(r === "ok" || r === "IMAP_CLOSED", "in-flight NOOP settles: " + r);
    a.eq(await later, "IMAP_CLOSED", "a command issued after close() in the handler rejects");
    await cp;
    a.eq(c.closed, true);
    a.ok(k >= 1);
    f.close();
    const g = fakeImap({ on(cmd) { if (cmd.verb === "NOOP") return "* 1 EXISTS\r\n* 2 EXISTS\r\n$T OK done"; } });
    const d = client(g);
    await d.connect();
    let m = 0;
    d.onEvent = () => { m++; d.dispose(); };
    const q = d.noop().then(() => "ok", (e) => e.code);
    a.eq(await q, "IMAP_CLOSED", "dispose() in the handler rejects the in-flight command");
    a.eq(m, 1, "no event after dispose()");
    a.eq(d.closed, true);
    await d.close();
    g.close();
});

await t.run();

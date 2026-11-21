// flags: --test-hooks
// covers: dyna:imap.ImapClient -- a dropped client keeps itself alive while work is in flight and is collectable once idle
// Every handle is dropped inside a frame only the client can resume; GCs are forced from timers while the server delays;
// each awaited promise and fetch iterator must still settle. A disposed or closed client must be collected
// (FinalizationRegistry), and dispose() with commands pending rejects them IMAP_CLOSED.
import { suite } from "../lib/kit.js";
import { ImapClient } from "dyna:imap";
import { fakeImap, sleep } from "./imap_fake.js";

const t = suite("test_imap_imap_client_inflight_gc");
const TMO = { timeoutMs: 8000 };
const gcStorm = () => { gc(); for (const ms of [0, 2, 5, 10, 20, 40, 90, 200]) setTimeout(() => gc(), ms); };
const opts = (f) => ({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil" });

t.test("connect, commands and a fetch iterator settle while only the client holds them", async (a) => {
    const f = fakeImap({ delay: 60, on(cmd) { if (cmd.verb === "FETCH") return "* 1 FETCH (FLAGS (\\Seen))\r\n* 2 FETCH (FLAGS ())\r\n$T OK done"; } });
    gcStorm();
    const r = await (async () => {
        const c = new ImapClient(opts(f));
        await c.connect();
        gcStorm();
        const s = await c.status("INBOX");
        const out = [];
        for await (const m of c.fetch("1:2", { flags: true })) { gcStorm(); out.push(m.seq); }
        await c.close();
        return [s, out];
    })();
    a.deep(r[1], [1, 2]);
    a.ok(r[0] && typeof r[0] === "object");
    f.close();
}, TMO);

t.test("fire-and-forget: a dropped client with queued commands still runs them", async (a) => {
    const f = fakeImap({ delay: 30 });
    let done = 0;
    await (async () => {
        const c = new ImapClient(opts(f));
        c.connect().then(async () => { await Promise.all(Array.from({ length: 5 }, () => c.noop().then(() => done++))); await c.close(); });
    })();
    gcStorm();
    for (let i = 0; i < 100 && f.st.closed === 0; i++) await sleep(20);
    a.eq(done, 5, "all five NOOPs completed");
    a.ok(f.st.cmds.some((x) => / LOGOUT$/.test(x)), "LOGOUT sent");
    f.close();
}, TMO);

t.test("idle, closed and disposed clients are collected", async (a) => {
    let fired = 0;
    const fr = new FinalizationRegistry(() => { fired++; });
    const f = fakeImap();
    await (async () => {
        fr.register(new ImapClient(opts(f)), 1);
        const c = new ImapClient(opts(f));
        await c.connect();
        await c.close();
        fr.register(c, 2);
        const d = new ImapClient(opts(f));
        await d.connect();
        d.dispose();
        fr.register(d, 3);
    })();
    for (let i = 0; i < 40 && fired < 3; i++) { gc(); await sleep(10); }
    a.eq(fired, 3, "three clients finalized");
    f.close();
}, TMO);

t.test("dispose() with commands in flight and an open iterator rejects IMAP_CLOSED", async (a) => {
    const f = fakeImap({ on(cmd) { if (cmd.verb === "NOOP" || cmd.verb === "FETCH") return null; } });
    const c = new ImapClient(opts(f));
    await c.connect();
    const p = c.noop();
    const it = c.fetch(1, { flags: true });
    const n = it.next();
    await sleep(20);
    c.dispose();
    await a.rejects(p, { code: "IMAP_CLOSED" });
    await a.rejects(n, { code: "IMAP_CLOSED" });
    a.eq(c.closed, true);
    c.dispose();
    await c.close();
    gcStorm();
    f.close();
}, TMO);

await t.run();

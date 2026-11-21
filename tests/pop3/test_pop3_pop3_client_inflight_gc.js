// flags: --test-hooks
// covers: dyna:pop3.Pop3Client -- a dropped client keeps itself alive while work is in flight and is collectable once idle
// Every handle is dropped inside a frame only the client can resume; GCs are forced from timers while the server delays; each awaited
// promise must still settle. Idle, closed and disposed clients are collected (FinalizationRegistry); dispose() with commands pending
// rejects them POP3_CLOSED.
import { suite } from "../lib/kit.js";
import { Pop3Client } from "dyna:pop3";
import { fakePop3, sleep } from "./pop3_fake.js";

const t = suite("test_pop3_pop3_client_inflight_gc");
const TMO = { timeoutMs: 8000 };
const gcStorm = () => { gc(); for (const ms of [0, 2, 5, 10, 20, 40, 90, 200]) setTimeout(() => gc(), ms); };
const opts = (f) => ({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil" });

t.test("connect, listings and a RETR settle while only the client holds them", async (a) => {
    const f = fakePop3({ delay: 40 });
    gcStorm();
    const r = await (async () => {
        const c = new Pop3Client(opts(f));
        await c.connect();
        gcStorm();
        const s = await c.stat();
        gcStorm();
        const l = await c.uidl();
        const m = await c.retr(2);
        await c.close();
        return [s, l, m.length];
    })();
    a.deep(r, [{ count: 2, size: 320 }, [{ msg: 1, uid: "uid-1" }, { msg: 2, uid: "uid-2" }], 200]);
    f.close();
}, TMO);

t.test("fire-and-forget: a dropped client with queued commands still runs them and QUITs", async (a) => {
    const f = fakePop3({ delay: 20 });
    let done = 0;
    await (async () => {
        const c = new Pop3Client(opts(f));
        c.connect().then(async () => { await Promise.all(Array.from({ length: 5 }, () => c.noop().then(() => done++))); await c.close(); });
    })();
    gcStorm();
    for (let i = 0; i < 100 && f.st.closed === 0; i++) await sleep(20);
    a.eq(done, 5, "all five NOOPs completed");
    a.ok(f.st.cmds.includes("QUIT"), "QUIT sent");
    f.close();
}, TMO);

t.test("idle, closed and disposed clients are collected", async (a) => {
    let fired = 0;
    const fr = new FinalizationRegistry(() => { fired++; });
    const f = fakePop3();
    await (async () => {
        fr.register(new Pop3Client(opts(f)), 1);
        const c = new Pop3Client(opts(f));
        await c.connect();
        await c.close();
        fr.register(c, 2);
        const d = new Pop3Client(opts(f));
        await d.connect();
        d.dispose();
        fr.register(d, 3);
    })();
    for (let i = 0; i < 40 && fired < 3; i++) { gc(); await sleep(10); }
    a.eq(fired, 3, "three clients finalized");
    f.close();
}, TMO);

t.test("dispose() with commands in flight and queued rejects POP3_CLOSED", async (a) => {
    const f = fakePop3({ caps: ["USER"], on(cmd) { if (cmd.verb === "RETR" || cmd.verb === "STAT") return null; } });
    const c = new Pop3Client(opts(f));
    await c.connect();
    const p = c.retr(1), q = c.stat();
    await sleep(20);
    c.dispose();
    await a.rejects(p, { code: "POP3_CLOSED" });
    await a.rejects(q, { code: "POP3_CLOSED" });
    a.eq(c.closed, true);
    gcStorm();
    f.close();
}, TMO);

await t.run();

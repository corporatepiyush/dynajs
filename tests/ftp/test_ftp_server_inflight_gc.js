// flags: --test-hooks
// covers: dyna:ftp.FtpServer -- GC while work is in flight: async onAuth/onCommand promises, a 4 MiB RETR and STOR run under forced
// GC storms with the server handle dropped (a listening server is pinned until close()); close() while a hook is pending or a
// transfer runs gives the client 421 / a closed connection and a late hook settlement is harmless; a closed server is collected.
import { suite } from "../lib/kit.js";
import { readBytes } from "dyna:file";
import { mkRoot, rmRoot, server, ctl, login, pasvPort, dataConn, pattern, sameBytes, sleep } from "./ftp_util.js";

const t = suite("test_ftp_server_inflight_gc");
const TMO = { timeoutMs: 15000 };
const gcStorm = () => { gc(); for (const ms of [0, 2, 5, 10, 20, 40, 90]) setTimeout(() => gc(), ms); };
let root = null;
const big = pattern(4 << 20, 5);

t.before(() => { root = mkRoot({ "big.bin": big }); });
t.after(() => rmRoot(root));

t.test("hooks and transfers settle under GC storms with the handle dropped", async (a) => {
    const ref = await (async () => {
        const s = server(root, {
            onAuth: (sess, l) => new Promise((res) => { gcStorm(); setTimeout(() => res({ root, perms: "elradfmw" }), 30); }),
            onCommand: async () => { gcStorm(); await sleep(5); return true; },
        });
        return new WeakRef(s);
    })();
    gcStorm();
    await sleep(50);
    const s = ref.deref();
    a.must(s, "a listening server stays alive without a JS reference");
    const port = s.port;
    const c = ctl(port);
    await login(c);
    gcStorm();
    a.eq((await c.cmd("TYPE I")).code, 200);
    let r = await c.cmd("EPSV");
    let d = dataConn(pasvPort(r.text));
    await d.ready;
    a.eq((await c.cmd("RETR big.bin")).code, 150);
    gcStorm();
    a.ok(sameBytes(await d.done, big), "RETR byte-exact under GC");
    a.eq((await c.reply()).code, 226);
    r = await c.cmd("EPSV");
    d = dataConn(pasvPort(r.text));
    await d.ready;
    a.eq((await c.cmd("STOR gc.bin")).code, 150);
    for (let o = 0; o < big.length; o += 1 << 20) { d.send(big.subarray(o, o + (1 << 20))); gcStorm(); await sleep(10); }
    await sleep(100);
    d.close();
    a.eq((await c.reply()).code, 226);
    a.ok(sameBytes(readBytes(root + "/gc.bin"), big), "STOR byte-exact under GC");
    c.close();
    s.close();
}, TMO);

t.test("close() while onAuth is pending: 421, then the late verdict is ignored", async (a) => {
    let release;
    const s = server(root, { onAuth: () => new Promise((res) => { release = res; }) });
    const c = ctl(s.port);
    await c.ready;
    a.eq((await c.reply()).code, 220);
    a.eq((await c.cmd("USER u")).code, 331);
    c.send("PASS p\r\n");
    await sleep(50);
    a.ok(typeof release === "function", "hook called");
    s.close();
    const r = await c.reply(3000);
    a.ok(r.code === 421 || r.code === 0, "421 or closed: " + r.raw);
    a.ok(await c.waitClose(3000));
    release({ root });
    gcStorm();
    await sleep(50);
    a.ok(s.closed);
}, TMO);

t.test("close() mid-transfer cuts the data and control connections", async (a) => {
    const s = server(root, { limits: { loginDelayMs: 0, bandwidth: 1 << 20 } });
    const c = ctl(s.port);
    await login(c);
    a.eq((await c.cmd("TYPE I")).code, 200);
    const r = await c.cmd("EPSV");
    const d = dataConn(pasvPort(r.text));
    await d.ready;
    a.eq((await c.cmd("RETR big.bin")).code, 150);
    await sleep(200);
    s.close();
    gcStorm();
    const got = await d.done;
    a.ok(got.length < big.length, "cut short: " + got.length);
    a.ok(await c.waitClose(3000));
}, TMO);

t.test("a closed server is collected", async (a) => {
    let fired = 0;
    const fr = new FinalizationRegistry(() => { fired++; });
    (() => { const s = server(root); fr.register(s, 1); s.close(); })();
    (() => { const s = server(root); fr.register(s, 2); s.dispose(); })();
    for (let i = 0; i < 20 && fired < 2; i++) { gc(); await sleep(10); }
    a.eq(fired, 2);
}, TMO);

await t.run();

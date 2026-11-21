// covers: dyna:ftp.FtpServer
// test_ftp_server_transfer_limits.js -- transfer-path limits and edge cases: a slow but progressing reader on a sendfile RETR
// that outlasts dataTimeoutMs and idleTimeoutMs still gets 226 and the next command is answered (deadlines refresh per chunk
// and after 226); a stalled reader gets 426; bandwidth caps the rate; a TYPE A upload whose CRs land on job boundaries is
// converted exactly (CR carried across 256 KiB jobs); repeated curl uploads on one session plateau in server peak RSS on any allocator (one reused per-session
// buffer, no per-job allocation to leak or quarantine) and that buffer leaves nativeSize 1 s after the last transfer; a data connection never opened gives 425 after dataTimeoutMs.
import { suite } from "../lib/kit.js";
import { readBytes, writeFile, exists } from "dyna:file";
import { memoryUsage } from "dyna:sys";
import { mkRoot, rmRoot, server, ctl, login, pasvPort, dataConn, latin1, bytes, pattern, sameBytes, sleep, curl, CURL } from "./ftp_util.js";

const t = suite("test_ftp_server_transfer_limits");
let root = null;
const servers = [];
const big = pattern(3 << 20, 13);
const huge = pattern(16 << 20, 17);
const mk = (o) => { const s = server(root, o); servers.push(s); return s; };

t.before(() => { root = mkRoot({ "big.bin": big, "huge.bin": huge }); });
t.after(() => { for (const s of servers) s.close(); rmRoot(root); });

async function session(s) {
    const c = ctl(s.port);
    await login(c);
    a_type(c);
    return c;
}
function a_type(c) { c.send("TYPE I\r\n"); }

t.test("a slow progressing RETR outlasts dataTimeoutMs and idleTimeoutMs", async (a) => {
    const s = mk({ limits: { loginDelayMs: 0, dataTimeoutMs: 1000, idleTimeoutMs: 1000 } });
    const c = await session(s);
    a.eq((await c.reply()).code, 200);
    const r = await c.cmd("EPSV");
    const d = dataConn(pasvPort(r.text), "127.0.0.1", { every: 512 << 10, ms: 100 });
    await d.ready;
    const t0 = Date.now();
    a.eq((await c.cmd("RETR huge.bin")).code, 150);
    const fin = await c.reply(20000);
    const srvMs = Date.now() - t0;
    a.eq(fin.code, 226, "226 after a server-side transfer of " + srvMs + " ms");
    a.ok(srvMs > 1200, "the server-side transfer outlasted both limits: " + srvMs);
    await sleep(300);
    a.eq((await c.cmd("NOOP")).code, 200, "idle deadline restarted at 226");
    a.ok(sameBytes(await d.done, huge), "byte-exact");
    c.close();
}, { timeoutMs: 20000 });

t.test("a stalled reader gets 426 after dataTimeoutMs", async (a) => {
    const s = mk({ limits: { loginDelayMs: 0, dataTimeoutMs: 1000 } });
    const c = await session(s);
    a.eq((await c.reply()).code, 200);
    const r = await c.cmd("EPSV");
    const d = dataConn(pasvPort(r.text), "127.0.0.1", { every: 1, ms: 60000 });
    await d.ready;
    a.eq((await c.cmd("RETR huge.bin")).code, 150);
    const t0 = Date.now();
    a.eq((await c.reply(6000)).code, 426);
    a.ok(Date.now() - t0 >= 900, "after the limit");
    d.close();
    a.eq((await c.cmd("NOOP")).code, 200);
    c.close();
}, { timeoutMs: 15000 });

t.test("a passive port nobody connects to gives 425 after dataTimeoutMs", async (a) => {
    const s = mk({ limits: { loginDelayMs: 0, dataTimeoutMs: 1000 } });
    const c = await session(s);
    a.eq((await c.reply()).code, 200);
    a.eq((await c.cmd("EPSV")).code, 229);
    a.eq((await c.cmd("RETR big.bin")).code, 150);
    a.eq((await c.reply(6000)).code, 425);
    c.close();
}, { timeoutMs: 15000 });

t.test("bandwidth caps the transfer rate", async (a) => {
    const s = mk({ limits: { loginDelayMs: 0, bandwidth: 1 << 20 } });
    const c = await session(s);
    a.eq((await c.reply()).code, 200);
    const r = await c.cmd("EPSV");
    const d = dataConn(pasvPort(r.text));
    await d.ready;
    const t0 = Date.now();
    a.eq((await c.cmd("RETR big.bin")).code, 150);
    a.ok(sameBytes(await d.done, big));
    const ms = Date.now() - t0;
    a.ok(ms >= 1700, "3 MiB at 1 MiB/s takes about 2 s or more: " + ms);
    a.eq((await c.reply()).code, 226);
    c.close();
}, { timeoutMs: 15000 });

t.test("TYPE A upload: CRs on job boundaries convert exactly", async (a) => {
    const s = mk();
    const c = await session(s);
    a.eq((await c.reply()).code, 200);
    a.eq((await c.cmd("TYPE A")).code, 200);
    let src = "", want = "";
    for (let i = 0; src.length < (3 << 20); i++) {
        const k = i % 5;
        const piece = k === 0 ? "\rx" : k === 1 ? "\r\n" : k === 2 ? "ab\r" : k === 3 ? "\n" : "\r\r\n";
        src += piece;
    }
    want = src.replace(/\r\n/g, "\n");
    const r = await c.cmd("EPSV");
    const d = dataConn(pasvPort(r.text));
    await d.ready;
    a.eq((await c.cmd("STOR crs.txt")).code, 150);
    const b = bytes(src);
    for (let o = 0; o < b.length; o += 65521) { d.send(b.subarray(o, o + 65521)); if ((o / 65521) % 8 === 7) await sleep(2); }
    await sleep(150);
    d.close();
    a.eq((await c.reply()).code, 226);
    const got = latin1(readBytes(root + "/crs.txt"));
    a.eq(got.length, want.length, "length");
    a.ok(got === want, "content");
    c.close();
}, { timeoutMs: 20000 });

t.test("TYPE A upload: a lone CR that ends exactly one 256 KiB job is joined with the next job", async (a) => {
    const s = mk();
    const c = await session(s);
    a.eq((await c.reply()).code, 200);
    a.eq((await c.cmd("TYPE A")).code, 200);
    const K = 256 << 10;
    const parts = ["a".repeat(K - 1) + "\r", "xyz" + "b".repeat(K - 4) + "\r", "\r\nend\r"];
    const want = parts.join("").replace(/\r\n/g, "\n");
    const r = await c.cmd("EPSV");
    const d = dataConn(pasvPort(r.text));
    await d.ready;
    a.eq((await c.cmd("STOR edge.txt")).code, 150);
    for (const p of parts) { d.send(bytes(p)); await sleep(200); }
    d.close();
    a.eq((await c.reply()).code, 226);
    const got = latin1(readBytes(root + "/edge.txt"));
    a.eq(got.length, want.length, "length");
    a.ok(got === want, "content: " + JSON.stringify(got.slice(K - 3, K + 6)));
    c.close();
}, { timeoutMs: 20000 });

t.test("repeated uploads plateau in peak RSS; the session buffer is freed 1 s after the last transfer", async (a) => {
    if (!exists(CURL)) a.skip("curl not installed at " + CURL);
    const s = mk();
    const up = pattern(2 << 20, 21);
    const src = root + "/rss-src.bin";
    writeFile(src, up);
    const many = async (k, tag) => {
        const args = [];
        for (let i = 0; i < k; i++) args.push("-T", src, "ftp://u:p@127.0.0.1:" + s.port + "/" + tag + i + ".bin");
        const r = await curl(args, { secs: 60 });
        if (r.code !== 0) throw new Error("curl " + r.code + " " + r.err);
    };
    await many(5, "w");
    const r0 = memoryUsage().peakRss;
    await many(25, "r");
    const grow = memoryUsage().peakRss - r0;
    a.ok(grow < 12 << 20, "server peak RSS growth over 25 x 2 MiB uploads on one session (client in another process): " + grow);
    a.ok(sameBytes(readBytes(root + "/r24.bin"), up));
    const c = await session(s);
    a.eq((await c.reply()).code, 200);
    const n0 = memoryUsage().nativeSize;
    const r = await c.cmd("EPSV");
    const d = dataConn(pasvPort(r.text));
    await d.ready;
    a.eq((await c.cmd("STOR held.bin")).code, 150);
    d.send(up.subarray(0, 1 << 20));
    await sleep(50);
    d.close();
    a.eq((await c.reply()).code, 226);
    const held = memoryUsage().nativeSize - n0;
    a.ok(held >= 3 << 19, "the session holds its transfer buffer after 226: " + held);
    await sleep(1500);
    const after = memoryUsage().nativeSize - n0;
    a.ok(after < 64 << 10, "freed after 1 s without a transfer: " + after);
    c.close();
}, { timeoutMs: 90000 });

await t.run();

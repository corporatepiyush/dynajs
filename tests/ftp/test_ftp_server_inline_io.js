// flags: --io-threads 0
// covers: dyna:ftp.FtpServer -- with --io-threads 0 the command, listing and transfer-chunk jobs run inline (the parked-job path):
// login with an async onAuth, pipelined commands, MLSD, a 3 MiB binary RETR and STOR, TYPE A both ways, ABOR mid-upload and a
// failed-login delay must behave exactly as on the pool.
import { suite } from "../lib/kit.js";
import { readBytes, readFile } from "dyna:file";
import { mkRoot, rmRoot, server, ctl, login, pasvPort, dataConn, latin1, bytes, pattern, sameBytes, sleep } from "./ftp_util.js";

const t = suite("test_ftp_server_inline_io");
let root = null, srv = null;
const big = pattern(3 << 20, 9);
const LINES = "line of text\n".repeat(200000);

t.before(() => {
    root = mkRoot({ "big.bin": big, "t.txt": "1\n2\n", "lines.txt": LINES });
    srv = server(root, { onAuth: async (s, l) => (l.password === "p" ? { root, perms: "elradfmw" } : false), limits: { loginDelayMs: 200 } });
});
t.after(() => { if (srv) srv.close(); rmRoot(root); });

async function epsv(c) {
    const r = await c.cmd("EPSV");
    const d = dataConn(pasvPort(r.text));
    await d.ready;
    return d;
}

t.test("inline jobs: login, pipelining, MLSD, RETR/STOR, TYPE A, ABOR, login delay", async (a) => {
    const c = ctl(srv.port);
    await c.ready;
    a.eq((await c.reply()).code, 220);
    a.eq((await c.cmd("USER u")).code, 331);
    const t0 = Date.now();
    c.send("PASS x\r\nUSER u\r\n");
    a.eq((await c.reply()).code, 530);
    a.eq((await c.reply()).code, 331);
    a.ok(Date.now() - t0 >= 150, "delay held inline too");
    a.eq((await c.cmd("PASS p")).code, 230);
    c.send("TYPE I\r\nPWD\r\nSYST\r\n");
    a.deep([(await c.reply()).code, (await c.reply()).code, (await c.reply()).code], [200, 257, 215]);
    let d = await epsv(c);
    a.eq((await c.cmd("MLSD")).code, 150);
    a.match(latin1(await d.done), /type=file;size=3145728;.* big\.bin\r\n/);
    a.eq((await c.reply()).code, 226);
    d = await epsv(c);
    a.eq((await c.cmd("RETR big.bin")).code, 150);
    a.ok(sameBytes(await d.done, big));
    a.eq((await c.reply()).code, 226);
    d = await epsv(c);
    a.eq((await c.cmd("STOR in.bin")).code, 150);
    for (let o = 0; o < big.length; o += 1 << 20) { d.send(big.subarray(o, o + (1 << 20))); await sleep(5); }
    await sleep(100);
    d.close();
    a.eq((await c.reply()).code, 226);
    a.ok(sameBytes(readBytes(root + "/in.bin"), big));
    a.eq((await c.cmd("TYPE A")).code, 200);
    d = await epsv(c);
    a.eq((await c.cmd("RETR t.txt")).code, 150);
    a.eq(latin1(await d.done), "1\r\n2\r\n");
    a.eq((await c.reply()).code, 226);
    d = await epsv(c);
    a.eq((await c.cmd("STOR a.txt")).code, 150);
    d.send(bytes("x\r\ny\r\n"));
    await sleep(50);
    d.close();
    a.eq((await c.reply()).code, 226);
    a.eq(readFile(root + "/a.txt"), "x\ny\n");
    d = await epsv(c);
    a.eq((await c.cmd("STOR ab.txt")).code, 150);
    d.send(bytes("partial"));
    await sleep(30);
    c.send("ABOR\r\n");
    a.eq((await c.reply()).code, 426);
    a.eq((await c.reply()).code, 226);
    d.close();
    a.eq((await c.cmd("QUIT")).code, 221);
    a.ok(await c.waitClose());
});

t.test("inline pump: RETR without sendfile and TYPE A RETR move many 256 KiB chunks", async (a) => {
    const s2 = server(root, { meta: { sendfile: false } });
    const c = ctl(s2.port);
    await login(c);
    a.eq((await c.cmd("TYPE I")).code, 200);
    let d = await epsv(c);
    a.eq((await c.cmd("RETR big.bin")).code, 150);
    a.ok(sameBytes(await d.done, big), "pumped RETR byte-exact");
    a.eq((await c.reply()).code, 226);
    a.eq((await c.cmd("TYPE A")).code, 200);
    d = await epsv(c);
    a.eq((await c.cmd("RETR lines.txt")).code, 150);
    a.ok(latin1(await d.done) === LINES.replace(/\n/g, "\r\n"), "TYPE A RETR over many chunks");
    a.eq((await c.reply()).code, 226);
    c.close();
    s2.close();
});

await t.run();

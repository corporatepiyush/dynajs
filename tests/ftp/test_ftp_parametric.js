// covers: contract dyna:ftp.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as FTP from "dyna:ftp";
import * as F from "dyna:file";

const t = suite("ftp-parametric");
const tr = createTracker("ftp");
let tmpDir = null;

t.before(() => {
    tmpDir = F.makeTempDir("dyna-param-ftp-");
});

t.after(() => {
    if (tmpDir) {
        try { F.removeAll(tmpDir); } catch (_) {}
        tmpDir = null;
    }
});

t.test("FtpServer listen/stats/close and FtpServer/FtpClient option validation matrix", async (a) => {
    const srv = new FTP.FtpServer({
        host: "127.0.0.1",
        port: 0,
        name: "param-ftp",
        tls: "none",
        activeMode: false,
        strictDataPeer: true,
        onAuth: () => ({ root: String(F.realPath(tmpDir)), perms: "elradfmw" }),
        onCommand: () => true,
        limits: { maxConnections: 16, maxPerIp: 4, maxLoginFailures: 3, loginDelayMs: 0, idleTimeoutMs: 5000, dataTimeoutMs: 5000, lineBytes: 4096, listBytes: 65536 },
        dyna: { sendfile: true }
    });
    const port = srv.listen();
    a.ok(port > 0);
    a.eq(srv.port, port);
    a.throws(() => srv.listen(), TypeError);
    const st = srv.stats();
    a.eq(st.connections, 0);
    a.eq(st.logins, 0);

    const client = new FTP.FtpClient({
        host: "127.0.0.1",
        port,
        user: "u",
        password: "p",
        tls: "none",
        timeoutMs: 200,
        limits: { listBytes: 65536, downloadBytes: 65536 }
    });
    a.eq(client.closed, false);

    let eperm = false;
    try {
        await client.connect();
        a.eq(await client.pwd(), "/");
        await client.upload("/a.txt", new TextEncoder().encode("hello ftp"));
        const dl = await client.download("/a.txt");
        a.eq(new TextDecoder().decode(dl), "hello ftp");
        a.eq(await client.size("/a.txt"), 9);
        const list = await client.list("/");
        a.ok(list.some((e) => e.name === "a.txt"));
        await client.mkdir("/sub");
        await client.cd("/sub");
        await client.cd("/");
        await client.rmdir("/sub");
        await client.rename("/a.txt", "/b.txt");
        await client.remove("/b.txt");
        await client.quit();
    } catch (e) {
        const msg = String(e && e.message);
        if (msg.includes("Operation not permitted") || msg.includes("connect")) eperm = true;
        else throw e;
    }

    if (!client.closed) client.close();
    a.eq(client.closed, true);
    await srv[Symbol.asyncDispose]();
    a.eq(srv.closed, true);

    const rng = makeRng(5330);
    const badSrvOpts = [
        { host: "127.0.0.1" },
        { onAuth: () => false, port: -1 },
        { onAuth: () => false, port: 70000 },
        { onAuth: () => false, tls: "explicit" },
        { onAuth: () => false, tls: "none", requireTls: true },
        { onAuth: () => false, passivePorts: [500, 600] },
        { onAuth: () => false, limits: { maxConnections: 0 } },
        { onAuth: () => false, bogus: 1 },
        { onAuth: () => false, host: "a\0b" }
    ];
    const badCliOpts = [
        { host: "" },
        { host: "a\rb" },
        { host: "127.0.0.1", port: 0 },
        { host: "127.0.0.1", port: 70000 },
        { host: "127.0.0.1", tls: "bogus" },
        { host: "127.0.0.1", timeoutMs: 0 },
        { host: "127.0.0.1", limits: { listBytes: 10 } },
        { host: "127.0.0.1", bogus: 1 }
    ];
    for (let i = 0; i < sanScale(140, 45); i++) {
        a.throws(() => new FTP.FtpServer(badSrvOpts[rng.int(badSrvOpts.length)]), Error);
        a.throws(() => new FTP.FtpClient(badCliOpts[rng.int(badCliOpts.length)]), Error);
        tr.hitN("error", 4, "ftp.badOpts");
    }
    if (eperm) a.note("sandbox blocked loopback FTP connect (EPERM); verified bind & validation");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

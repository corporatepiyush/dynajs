// covers: dyna:ftp.FtpServer
// test_ftp_server_security.js -- the secure defaults one by one: ".." above the root (550), symlinks never followed (in or out of
// the root, for CWD/RETR/STOR/LIST), NUL and control bytes in arguments, PORT/EPRT off by default (502) and when on never to another
// host or a port < 1024 (FTP bounce, 501), every file verb refused before login (530), the login delay and the 421 after
// maxLoginFailures, maxPerIp and maxConnections (421), the passive data peer check (a data connection from another address is
// closed, counted in stats().refused), per-user perms, onAuth/onCommand verdicts failing closed, and the idle timeout (421).
import { suite } from "../lib/kit.js";
import { symlink, writeFile, makeDir, exists, readFile, makeTempDir } from "dyna:file";
import { TCPServer } from "dyna:net";
import { mkRoot, rmRoot, server, ctl, login, pasvPort, dataConn, latin1, bytes, sleep } from "./ftp_util.js";

const t = suite("test_ftp_server_security");
let root = null, outside = null;
const servers = [];
const mk = (o) => { const s = server(root, o); servers.push(s); return s; };

t.before(() => {
    root = mkRoot();
    outside = String(makeTempDir("ftpout"));
    writeFile(outside + "/secret.txt", "TOP SECRET\n");
    symlink(outside, root + "/evil");
    symlink(outside + "/secret.txt", root + "/evil.txt");
    symlink("hello.txt", root + "/inner-link");
    symlink(outside + "/new.txt", root + "/dangling");
});
t.after(() => { for (const s of servers) s.close(); rmRoot(root); rmRoot(outside); });

async function session(s, user, pass) {
    const c = ctl(s.port);
    await login(c, user, pass);
    return c;
}

t.test(".. never leaves the root; absolute paths are virtual", async (a) => {
    const s = mk();
    const c = await session(s);
    a.eq((await c.cmd("CWD ..")).code, 550);
    a.eq((await c.cmd("CDUP")).code, 550, "CDUP at the root");
    a.eq((await c.cmd("CWD pub")).code, 250);
    a.eq((await c.cmd("SIZE ../../../../etc/passwd")).code, 550);
    a.eq((await c.cmd("SIZE /../hello.txt")).code, 550);
    a.eq((await c.cmd("SIZE /etc/passwd")).code, 550, "/etc/passwd is <root>/etc/passwd");
    a.eq((await c.cmd("TYPE I")).code, 200);
    a.match((await c.cmd("SIZE ../hello.txt")).raw, /^213 12\r\n/, ".. inside the root works");
    a.match((await c.cmd("SIZE ./../pub/./a.bin")).raw, /^213 1000\r\n/);
    a.eq((await c.cmd("MKD ../../x")).code, 550);
    c.close();
});

t.test("symlinks are never followed: CWD, RETR, SIZE, STOR, DELE through a link", async (a) => {
    const s = mk();
    const c = await session(s);
    a.eq((await c.cmd("TYPE I")).code, 200);
    a.eq((await c.cmd("CWD evil")).code, 550, "CWD into a link to outside");
    a.eq((await c.cmd("SIZE evil/secret.txt")).code, 550, "walk through a link");
    a.eq((await c.cmd("SIZE evil.txt")).code, 550, "SIZE of a link");
    a.eq((await c.cmd("SIZE inner-link")).code, 550, "a link inside the root is not followed either");
    const r = await c.cmd("EPSV");
    const d = dataConn(pasvPort(r.text));
    await d.ready;
    a.eq((await c.cmd("RETR evil.txt")).code, 550, "RETR of a link to outside");
    a.eq((await c.cmd("STOR dangling")).code, 550, "STOR onto a dangling link must not create outside");
    a.ok(!exists(outside + "/new.txt"), "nothing written outside");
    a.eq((await c.cmd("STOR evil/new.txt")).code, 550);
    a.ok(!exists(outside + "/new.txt"));
    a.eq((await c.cmd("MLSD")).code, 150);
    const ml = latin1(await d.done);
    a.eq((await c.reply()).code, 226);
    a.match(ml, /type=OS\.unix=slink;[^\r]* evil\r\n/, "links are listed as slink");
    a.ok(!ml.includes("secret"), "no target contents");
    a.eq((await c.cmd("DELE evil.txt")).code, 250, "DELE removes the link itself");
    a.ok(exists(outside + "/secret.txt"), "target kept");
    c.close();
});

t.test("NUL, control bytes and invalid UTF-8 in arguments are refused", async (a) => {
    const s = mk();
    const c = await session(s);
    c.send(bytes("SIZE hello\x00.txt\r\n"));
    a.ok([500, 501, 553].includes((await c.reply()).code), "NUL");
    c.send(bytes("SIZE hel\x01lo.txt\r\n"));
    a.ok([500, 501, 553].includes((await c.reply()).code), "control byte");
    c.send(bytes("MKD \xc3\x28\r\n"));
    a.ok([500, 501, 553].includes((await c.reply()).code), "invalid UTF-8");
    c.send(bytes("MKD caf\xc3\xa9\r\n"));
    a.eq((await c.reply()).code, 257, "valid UTF-8 name");
    a.ok(exists(root + "/café"));
    c.close();
});

t.test("PORT/EPRT: off by default; when on, never to another host or a port below 1024", async (a) => {
    const s0 = mk();
    let c = await session(s0);
    a.eq((await c.cmd("PORT 127,0,0,1,200,10")).code, 502);
    a.eq((await c.cmd("EPRT |1|127.0.0.1|51210|")).code, 502);
    c.close();
    const s = mk({ activeMode: true });
    c = await session(s);
    const f = await c.cmd("FEAT");
    a.ok(f.raw.includes(" EPRT\r\n"), "EPRT in FEAT when active");
    a.eq((await c.cmd("PORT 10,0,0,1,200,10")).code, 501, "bounce to another host");
    a.eq((await c.cmd("PORT 127,0,0,1,0,21")).code, 501, "privileged port");
    a.eq((await c.cmd("PORT 127,0,0,1,3,255")).code, 501, "port 1023");
    a.eq((await c.cmd("EPRT |1|192.168.1.1|5000|")).code, 501);
    a.eq((await c.cmd("EPRT |2|::1|5000|")).code, 501, "IPv6 EPRT on an IPv4 control connection is another host");
    a.eq((await c.cmd("EPRT |3|x|5000|")).code, 522, "unknown network protocol");
    a.eq((await c.cmd("PORT 127,0,0,1")).code, 501);
    let got = null, gotRes;
    const done = new Promise((r) => { gotRes = r; });
    const chunks = [];
    const ls = new TCPServer({ port: 0 });
    ls.start({ data: (cn, b) => chunks.push(latin1(b)), close: () => { got = chunks.join(""); gotRes(); } });
    a.ok(ls.port >= 1024);
    a.eq((await c.cmd(`PORT 127,0,0,1,${ls.port >> 8},${ls.port & 255}`)).code, 200, "PORT 1024 to the control peer");
    a.eq((await c.cmd("RETR hello.txt")).code, 150);
    await done;
    a.eq((await c.reply()).code, 226);
    a.eq(got, "hello world\n", "active RETR");
    ls.close();
    c.close();
});

t.test("every file verb before login is 530", async (a) => {
    const s = mk();
    const c = ctl(s.port);
    await c.ready;
    a.eq((await c.reply()).code, 220);
    for (const v of ["CWD /", "CDUP", "PWD", "LIST", "NLST", "MLSD", "MLST", "RETR hello.txt", "STOR x", "APPE x", "DELE hello.txt", "RMD pub", "MKD x", "RNFR hello.txt", "RNTO x", "SIZE hello.txt", "MDTM hello.txt", "PASV", "EPSV", "PORT 127,0,0,1,4,1", "REST 0", "TYPE I", "STAT /", "ALLO 1", "SITE CHMOD 777 x"])
        a.eq((await c.cmd(v)).code, 530, v);
    a.ok(exists(root + "/hello.txt"));
    c.close();
});

t.test("failed logins are delayed and the session closes after maxLoginFailures", async (a) => {
    const s = mk({ limits: { loginDelayMs: 300, maxLoginFailures: 3 } });
    const c = ctl(s.port);
    await c.ready;
    a.eq((await c.reply()).code, 220);
    a.eq((await c.cmd("USER u")).code, 331);
    let t0 = Date.now();
    c.send("PASS bad\r\nNOOP\r\n");
    a.eq((await c.reply()).code, 530);
    a.ok(Date.now() - t0 >= 250, "the 530 itself is delayed: " + (Date.now() - t0));
    a.eq((await c.reply()).code, 200);
    a.ok(Date.now() - t0 >= 250, "the next command waits loginDelayMs: " + (Date.now() - t0));
    a.eq((await c.cmd("USER u")).code, 331);
    a.eq((await c.cmd("PASS bad")).code, 530);
    a.eq((await c.cmd("USER u")).code, 331);
    t0 = Date.now();
    a.eq((await c.cmd("PASS p")).code, 230, "a good password after the delay still works");
    c.close();
    const d = ctl(s.port);
    await d.ready;
    a.eq((await d.reply()).code, 220);
    for (let i = 0; i < 2; i++) {
        a.eq((await d.cmd("USER u")).code, 331);
        a.eq((await d.cmd("PASS no")).code, 530);
    }
    a.eq((await d.cmd("USER u")).code, 331);
    a.eq((await d.cmd("PASS no")).code, 421, "third failure");
    a.ok(await d.waitClose(), "closed");
    a.ok(s.stats().loginFailures >= 4);
});

t.test("maxPerIp and maxConnections refuse with 421", async (a) => {
    const s = mk({ limits: { loginDelayMs: 0, maxPerIp: 2 } });
    const c1 = ctl(s.port), c2 = ctl(s.port);
    await c1.ready; await c2.ready;
    a.eq((await c1.reply()).code, 220);
    a.eq((await c2.reply()).code, 220);
    const c3 = ctl(s.port);
    await c3.ready;
    a.eq((await c3.reply()).code, 421);
    a.ok(await c3.waitClose());
    c1.close();
    await sleep(50);
    const c4 = ctl(s.port);
    await c4.ready;
    a.eq((await c4.reply()).code, 220, "a slot frees up after a close");
    c2.close(); c4.close();
    const m = mk({ limits: { loginDelayMs: 0, maxConnections: 1 } });
    const x1 = ctl(m.port);
    await x1.ready;
    a.eq((await x1.reply()).code, 220);
    const x2 = ctl(m.port);
    await x2.ready;
    a.eq((await x2.reply()).code, 421);
    x1.close();
    a.ok(s.stats().refused >= 1 && m.stats().refused >= 1);
});

t.test("passive data from another address than the control peer is closed (strictDataPeer)", async (a) => {
    let s;
    try { s = mk({ host: "::" }); } catch (e) { a.skip("no dual-stack listener: " + e.message); }
    const c = ctl(s.port, "::1");
    await login(c);
    a.eq((await c.cmd("PASV")).code, 425, "PASV over IPv6 control");
    const r = await c.cmd("EPSV");
    a.eq(r.code, 229);
    const port = pasvPort(r.text);
    const bad = dataConn(port, "127.0.0.1");
    await bad.ready;
    const got = await Promise.race([bad.done, sleep(2000).then(() => null)]);
    a.ok(got !== null, "foreign data connection closed by the server within 2 s");
    if (got === null) bad.close();
    else a.eq(latin1(got), "", "nothing sent to the foreign peer");
    a.ok(s.stats().refused >= 1, "counted");
    const good = dataConn(port, "::1");
    await good.ready;
    a.eq((await c.cmd("RETR hello.txt")).code, 150);
    a.eq(latin1(await good.done), "hello world\n");
    a.eq((await c.reply()).code, 226);
    c.close();
});

t.test("perms: the default elr user cannot write, delete, rename or make directories", async (a) => {
    const s = mk();
    const c = await session(s, "ro", "p");
    a.eq((await c.cmd("MKD x")).code, 550);
    a.eq((await c.cmd("DELE hello.txt")).code, 550);
    a.eq((await c.cmd("RNFR hello.txt")).code, 550);
    a.eq((await c.cmd("STOR new.txt")).code, 550);
    a.eq((await c.cmd("APPE hello.txt")).code, 550);
    a.eq((await c.cmd("CWD pub")).code, 250);
    a.ok(!exists(root + "/x") && exists(root + "/hello.txt"));
    c.close();
});

t.test("onAuth and onCommand fail closed", async (a) => {
    const seen = [];
    const s = mk({
        onAuth: async (sess, l) => {
            if (l.user === "rel") return { root: "relative/dir" };
            if (l.user === "badperm") return { root, perms: "elrz" };
            if (l.user === "throw") throw new Error("x");
            if (l.user === "true") return true;
            if (l.user === "missing") return { root: root + "/nope" };
            return { root, perms: "elradfmw" };
        },
        onCommand: (sess, cmd) => {
            seen.push([sess.user, cmd.command, cmd.argument, cmd.path]);
            if (cmd.command === "DELE") return false;
            if (cmd.command === "MKD") return { code: 452, message: "quota\r\n421 fake" };
            if (cmd.command === "RMD") throw new Error("boom");
            if (cmd.command === "SIZE") return Promise.resolve(true);
            if (cmd.command === "MDTM") return { code: 200, message: "not an error code" };
            return undefined;
        },
    });
    for (const u of ["rel", "badperm", "throw", "true", "missing"]) {
        const c = ctl(s.port);
        await c.ready;
        a.eq((await c.reply()).code, 220);
        a.eq((await c.cmd("USER " + u)).code, 331);
        a.eq((await c.cmd("PASS p")).code, 530, "onAuth result for " + u);
        c.close();
    }
    const c = await session(s, "ok", "p");
    a.eq((await c.cmd("DELE hello.txt")).code, 550);
    const m = await c.cmd("MKD q");
    a.eq(m.code, 452);
    a.ok(!m.raw.includes("\r\n421"), "the message cannot inject a reply line: " + JSON.stringify(m.raw));
    a.eq((await c.cmd("RMD pub")).code, 451);
    a.eq((await c.cmd("TYPE I")).code, 200);
    a.eq((await c.cmd("SIZE hello.txt")).code, 213);
    a.eq((await c.cmd("MDTM hello.txt")).code, 451, "a non 4xx/5xx code is an invalid verdict");
    a.eq((await c.cmd("NOOP")).code, 200);
    a.ok(exists(root + "/hello.txt") && exists(root + "/pub") && !exists(root + "/q"));
    a.deep(seen.find((x) => x[1] === "DELE"), ["ok", "DELE", "hello.txt", "/hello.txt"]);
    a.ok(!seen.some((x) => x[1] === "NOOP"), "NOOP skips onCommand");
    a.ok(s.stats().hookErrors >= 4);
    c.close();
});

t.test("an idle control connection gets 421 and is closed", async (a) => {
    const s = mk({ limits: { loginDelayMs: 0, idleTimeoutMs: 1000 } });
    const c = ctl(s.port);
    await c.ready;
    a.eq((await c.reply()).code, 220);
    const r = await c.reply(4000);
    a.eq(r.code, 421);
    a.ok(await c.waitClose(3000));
}, { timeoutMs: 8000 });

await t.run();

// covers: dyna:ftp.FtpServer
// test_ftp_server_tls.js -- RFC 4217 control-channel rules: FEAT advertises AUTH TLS/PBSZ/PROT, USER before AUTH TLS is 530 by
// default, PBSZ/PROT before AUTH are 503, plaintext pipelined after AUTH TLS is discarded (no reply leaks before the handshake,
// the CVE-2011-0411 class; a MITM proxy appends USER/PASS to AUTH TLS and the commands never run after the handshake), data TLS bound to this control session (another client.s resumed session is 522), an unknown AUTH mechanism is 504, and over a real TLS control channel (openssl s_client -starttls ftp)
// PBSZ 0 / PROT C (534) / PROT P / PROT S (536) / a second AUTH (503); implicit FTPS closes on a plaintext client; requireTls false
// allows a plaintext login. Missing openssl skips the s_client case.
import { suite } from "../lib/kit.js";
import { Spawn, Which } from "dyna:sys";
import { testCert } from "../lib/services.js";
import { TCPServer } from "dyna:net";
import { mkRoot, rmRoot, server, ctl, login, td, te, sleep, latin1, bytes, pasvPort, dataConn } from "./ftp_util.js";

const t = suite("test_ftp_server_tls");
let root = null, cert = null;
const servers = [];
const mk = (o) => { const s = server(root, { tls: "explicit", cert: cert.cert, key: cert.key, ...o }); servers.push(s); return s; };

t.before(() => { root = mkRoot(); cert = testCert(); });
t.after(() => { for (const s of servers) s.close(); rmRoot(root); if (cert) rmRoot(cert.dir); });

function need(a) { if (!cert) a.skip("openssl could not make a test certificate"); }

t.test("FEAT, USER before AUTH TLS, PBSZ/PROT before AUTH, unknown mechanism", async (a) => {
    need(a);
    const s = mk();
    const c = ctl(s.port);
    await c.ready;
    a.eq((await c.reply()).code, 220);
    const f = await c.cmd("FEAT");
    for (const k of [" AUTH TLS\r\n", " PBSZ\r\n", " PROT\r\n"]) a.ok(f.raw.includes(k), "FEAT has " + k.trim());
    a.eq((await c.cmd("USER u")).code, 530, "TLS required before USER");
    a.eq((await c.cmd("PBSZ 0")).code, 503);
    a.eq((await c.cmd("PROT P")).code, 503);
    a.eq((await c.cmd("AUTH KERBEROS")).code, 504);
    a.eq((await c.cmd("CCC")).code, 530, "CCC before login");
    c.close();
});

t.test("plaintext pipelined after AUTH TLS is discarded", async (a) => {
    need(a);
    const s = mk({ requireTls: false });
    const c = ctl(s.port);
    await c.ready;
    a.eq((await c.reply()).code, 220);
    c.send("AUTH TLS\r\nUSER u\r\nPASS p\r\n");
    a.eq((await c.reply()).code, 234);
    await sleep(300);
    a.eq(c.pending, "", "no plaintext reply after 234");
    const r = await c.reply(200);
    a.eq(r.code, -1, "nothing else answered: " + r.raw);
    c.close();
});

t.test("requireTls false allows a plaintext login", async (a) => {
    need(a);
    const s = mk({ requireTls: false, requireProtP: false });
    const c = ctl(s.port);
    await login(c);
    a.eq((await c.cmd("PWD")).code, 257);
    c.close();
});

t.test("implicit FTPS: a plaintext client gets no greeting and is closed", async (a) => {
    need(a);
    const s = server(root, { tls: "implicit", cert: cert.cert, key: cert.key });
    servers.push(s);
    const c = ctl(s.port);
    await c.ready;
    c.send("USER u\r\n");
    a.ok(await c.waitClose(5000), "closed");
    a.eq(c.pending, "", "no plaintext greeting");
});

t.test("over TLS (openssl s_client -starttls ftp): PBSZ, PROT C/P/S, second AUTH", async (a) => {
    need(a);
    const ossl = Which("openssl");
    if (!ossl) a.skip("openssl not on PATH");
    const s = mk();
    const p = new Spawn(ossl, ["s_client", "-starttls", "ftp", "-connect", "127.0.0.1:" + s.port, "-CAfile", cert.ca, "-quiet", "-ign_eof"], {
        input: "USER u\r\nPASS p\r\nPROT P\r\nPBSZ 0\r\nPROT C\r\nPROT S\r\nPROT P\r\nAUTH TLS\r\nPWD\r\nQUIT\r\n", timeoutMs: 20000,
    });
    const out = [];
    const rd = (async () => { for await (const ch of p.stdout) out.push(td.decode(ch)); })();
    const er = (async () => { for await (const ch of p.stderr) void ch; })();
    await Promise.all([rd, er]);
    await p.wait();
    p.close();
    const codes = out.join("").split("\r\n").filter((l) => /^\d{3} /.test(l)).map((l) => +l.slice(0, 3));
    a.deep(codes, [331, 230, 503, 200, 534, 536, 200, 503, 257, 221], "replies over the TLS control channel");
}, { timeoutMs: 30000 });

function sclient(args, stdin) {
    const p = new Spawn(Which("openssl"), ["s_client", ...args, "-quiet"], { stdin: stdin ? "pipe" : "ignore", timeoutMs: 20000 });
    let buf = "";
    const waiters = [];
    const pump = (async () => { for await (const ch of p.stdout) { buf += td.decode(ch); for (const w of waiters.splice(0)) w(); } for (const w of waiters.splice(0)) w(); })();
    const drain = (async () => { for await (const ch of p.stderr) void ch; })();
    return {
        p,
        get out() { return buf; },
        write(s) { return p.stdin.write(te.encode(s)); },
        async waitFor(re, ms = 8000) {
            const t0 = Date.now();
            while (!re.test(buf) && Date.now() - t0 < ms) await Promise.race([new Promise((r) => waiters.push(r)), sleep(50)]);
            return re.exec(buf);
        },
        async end() { try { p.stdin.close(); } catch (e) { void e; } await Promise.all([pump, drain]); await p.wait(); p.close(); },
    };
}

t.test("data TLS must resume this control connection's session (another client's session gets 522)", async (a) => {
    need(a);
    if (!Which("openssl")) a.skip("openssl not on PATH");
    const s = mk();
    const ctlArgs = (sess) => ["-starttls", "ftp", "-connect", "127.0.0.1:" + s.port, "-CAfile", cert.ca, "-sess_out", sess, "-ign_eof"];
    const bFile = cert.dir + "/b.sess", aFile = cert.dir + "/a.sess";
    const b = sclient(ctlArgs(bFile), true);
    await b.write("USER u\r\nPASS p\r\n");
    a.ok(await b.waitFor(/^230 /m), "B logged in");
    const A = sclient(ctlArgs(aFile), true);
    await A.write("USER u\r\nPASS p\r\nPBSZ 0\r\nPROT P\r\nTYPE I\r\nEPSV\r\n");
    let m = await A.waitFor(/^229 .*\(\|\|\|(\d+)\|\)/m);
    a.must(m, "A got EPSV: " + A.out);
    const stolen = sclient(["-connect", "127.0.0.1:" + m[1], "-CAfile", cert.ca, "-sess_in", bFile], true);
    await sleep(300);
    await A.write("RETR hello.txt\r\n");
    a.ok(await A.waitFor(/^522 /m), "B's session on A's data connection is 522: " + A.out.slice(-200));
    await stolen.end();
    a.ok(!stolen.out.includes("hello world"), "no file bytes over the stolen session");
    await A.write("EPSV\r\n");
    m = await A.waitFor(/229 [\s\S]*\n229 .*\(\|\|\|(\d+)\|\)/);
    const own = sclient(["-connect", "127.0.0.1:" + m[1], "-CAfile", cert.ca, "-sess_in", aFile], true);
    await sleep(300);
    await A.write("RETR hello.txt\r\n");
    a.ok(await A.waitFor(/^226 /m), "A's own session is accepted: " + A.out.slice(-200));
    await own.waitFor(/hello world/, 3000);
    a.ok(own.out.includes("hello world\n"), "file bytes over A's own session");
    await own.end();
    await A.write("QUIT\r\n");
    await b.write("QUIT\r\n");
    await A.end();
    await b.end();
}, { timeoutMs: 40000 });

t.test("MITM injection: commands appended after AUTH TLS in the same segment never run after the handshake", async (a) => {
    need(a);
    if (!Which("openssl")) a.skip("openssl not on PATH");
    let auths = 0;
    const s = mk({ onAuth: (sess, l) => { auths++; return { root }; } });
    const px = new TCPServer({ port: 0 });
    px.start({
        connect(cc) {
            cc.q = [];
            cc.up = null;
            TCPServer.connect({ host: "127.0.0.1", port: s.port }, {
                connect(u) { if (!u) { cc.close(); return; } cc.up = u; u.down = cc; for (const b of cc.q) u.write(b); cc.q = null; },
                data(u, b) { try { u.down.write(b); } catch (e) { void e; } },
                close(u) { try { u.down.close(); } catch (e) { void e; } },
            });
        },
        data(cc, b) {
            const str = latin1(b);
            const out = str.includes("AUTH TLS\r\n") ? bytes(str.replace("AUTH TLS\r\n", "AUTH TLS\r\nUSER u\r\nPASS p\r\n")) : b;
            if (cc.up) cc.up.write(out); else cc.q.push(out);
        },
        close(cc) { if (cc.up) try { cc.up.close(); } catch (e) { void e; } },
    });
    const p = new Spawn(Which("openssl"), ["s_client", "-starttls", "ftp", "-connect", "127.0.0.1:" + px.port, "-CAfile", cert.ca, "-quiet", "-ign_eof"], { input: "PWD\r\nQUIT\r\n", timeoutMs: 20000 });
    let out = "";
    await Promise.all([(async () => { for await (const ch of p.stdout) out += td.decode(ch); })(), (async () => { for await (const ch of p.stderr) void ch; })()]);
    await p.wait();
    p.close();
    px.close();
    const codes = out.split("\r\n").filter((l) => /^\d{3} /.test(l)).map((l) => +l.slice(0, 3));
    a.deep(codes, [530, 221], "PWD over TLS is 530: the injected USER/PASS were discarded");
    a.eq(auths, 0, "onAuth never ran");
}, { timeoutMs: 30000 });

t.test("an upload over TLS that ends without close_notify is 426, not 226", async (a) => {
    need(a);
    const s = server(root, { tls: "implicit", cert: cert.cert, key: cert.key, requireSessionReuse: false });
    servers.push(s);
    const tls = { ca: cert.ca, servername: "localhost" };
    const c = ctl(s.port, "127.0.0.1", tls);
    await login(c);
    a.eq((await c.cmd("PBSZ 0")).code, 200);
    a.eq((await c.cmd("PROT P")).code, 200);
    a.eq((await c.cmd("TYPE I")).code, 200);
    const r = await c.cmd("EPSV");
    const d = dataConn(pasvPort(r.text), "127.0.0.1", null, tls);
    a.eq((await c.cmd("STOR trunc.bin")).code, 150);
    await d.ready;
    d.send(bytes("partial upload"));
    await sleep(100);
    d.close();
    a.eq((await c.reply(5000)).code, 426, "a bare FIN on a TLS data connection is a truncation");
    c.close();
}, { timeoutMs: 20000 });

await t.run();

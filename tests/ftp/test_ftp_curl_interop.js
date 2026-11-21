// covers: dyna:ftp.FtpServer
// test_ftp_curl_interop.js -- differential interop against curl (/opt/homebrew/bin/curl, an independent FTP/FTPS client):
// LIST/NLST, EPSV (default) and PASV (--disable-epsv), byte-exact RETR and STOR of an 8 MiB file, -C - resume both ways,
// -T upload and APPE (--append), -Q quote commands, a wrong password (curl exit 67), explicit FTPS with --ssl-reqd and a
// pinned --cacert under the secure defaults (TLS before USER, PROT P, data TLS session reuse) and implicit FTPS (ftps://).
// Missing curl skips; a server start failure fails.
import { suite } from "../lib/kit.js";
import { exists, readBytes, writeFile, readFile } from "dyna:file";
import { testCert } from "../lib/services.js";
import { CURL, mkRoot, rmRoot, server, curl, pattern, sameBytes, td } from "./ftp_util.js";

const t = suite("test_ftp_curl_interop");
let root = null, srv = null, cert = null, tsrv = null, isrv = null;
const big = pattern(8 << 20, 11);

t.before(() => {
    root = mkRoot({ "big.bin": big, "dir/x.txt": "x\n" });
    srv = server(root);
    cert = testCert();
});
t.after(() => {
    for (const s of [srv, tsrv, isrv]) if (s) s.close();
    rmRoot(root);
    if (cert) rmRoot(cert.dir);
});

function need(a) { if (!exists(CURL)) a.skip("curl not installed at " + CURL); }
const url = (p = "/") => `ftp://u:p@127.0.0.1:${srv.port}${p}`;

t.test("LIST and NLST (--list-only) over EPSV", async (a) => {
    need(a);
    const r = await curl([url("/")]);
    a.eq(r.code, 0, r.err);
    const s = td.decode(r.out);
    a.match(s, /^-[-rwx]{9} +\d+ ftp +ftp +12 \w{3} [ \d]\d [ \d]\d[:\d]\d\d hello\.txt\r?$/m, "ls -l line for hello.txt");
    a.match(s, /^d.* pub\r?$/m);
    const n = await curl(["--list-only", url("/")]);
    a.eq(n.code, 0, n.err);
    a.deep(td.decode(n.out).split(/\r?\n/).filter(Boolean).sort(), ["big.bin", "dir", "hello.txt", "pub"]);
});

t.test("RETR byte-exact over PASV (--disable-epsv) and EPSV", async (a) => {
    need(a);
    const r1 = await curl(["--disable-epsv", url("/hello.txt")]);
    a.eq(r1.code, 0, r1.err);
    a.eq(td.decode(r1.out), "hello world\n");
    const r2 = await curl([url("/big.bin")]);
    a.eq(r2.code, 0, r2.err);
    a.ok(sameBytes(r2.out, big), "8 MiB RETR byte-exact");
});

t.test("STOR -T byte-exact, APPE --append, -Q MKD and post-quote DELE", async (a) => {
    need(a);
    const src = root + "/../ftp-up-" + Math.random().toString(36).slice(2) + ".bin";
    writeFile(src, big);
    const r = await curl(["-T", src, url("/up.bin")]);
    a.eq(r.code, 0, r.err);
    a.ok(sameBytes(readBytes(root + "/up.bin"), big), "8 MiB STOR byte-exact");
    writeFile(src, "tail");
    const ap = await curl(["--append", "-T", src, url("/hello.txt")]);
    a.eq(ap.code, 0, ap.err);
    a.eq(readFile(root + "/hello.txt"), "hello world\ntail");
    writeFile(root + "/hello.txt", "hello world\n");
    const q = await curl(["-Q", "MKD /made", "-Q", "-DELE /up.bin", url("/")]);
    a.eq(q.code, 0, q.err);
    a.ok(exists(root + "/made"), "MKD made the directory");
    a.ok(!exists(root + "/up.bin"), "post-quote DELE removed the file");
    rmRoot(src);
});

t.test("-C - resume: download and upload", async (a) => {
    need(a);
    const part = root + "/../ftp-part-" + Math.random().toString(36).slice(2) + ".bin";
    writeFile(part, big.subarray(0, 3000000));
    const r = await curl(["-C", "-", "-o", part, url("/big.bin")]);
    a.eq(r.code, 0, r.err);
    a.ok(sameBytes(readBytes(part), big), "resumed RETR (REST) byte-exact");
    writeFile(root + "/half.bin", big.subarray(0, 5000001));
    const u = await curl(["-C", "-", "-T", part, url("/half.bin")]);
    a.eq(u.code, 0, u.err);
    a.ok(sameBytes(readBytes(root + "/half.bin"), big), "resumed STOR byte-exact");
    rmRoot(part);
});

t.test("wrong password is curl exit 67 (530)", async (a) => {
    need(a);
    const r = await curl([`ftp://u:wrong@127.0.0.1:${srv.port}/`]);
    a.eq(r.code, 67, r.err);
});

t.test("explicit FTPS --ssl-reqd with pinned CA: list, RETR, STOR under the secure defaults", async (a) => {
    need(a);
    if (!cert) a.skip("openssl could not make a test certificate");
    tsrv = server(root, { tls: "explicit", cert: cert.cert, key: cert.key });
    const base = `ftp://u:p@localhost:${tsrv.port}`;
    const l = await curl(["--ssl-reqd", "--cacert", cert.ca, "--list-only", base + "/"]);
    a.eq(l.code, 0, l.err);
    a.match(td.decode(l.out), /hello\.txt/);
    const g = await curl(["--ssl-reqd", "--cacert", cert.ca, base + "/big.bin"]);
    a.eq(g.code, 0, g.err);
    a.ok(sameBytes(g.out, big), "FTPS RETR byte-exact");
    const src = root + "/../ftp-tup-" + Math.random().toString(36).slice(2) + ".bin";
    writeFile(src, big.subarray(0, 1 << 20));
    const u = await curl(["--ssl-reqd", "--cacert", cert.ca, "-T", src, base + "/tls-up.bin"]);
    a.eq(u.code, 0, u.err);
    a.ok(sameBytes(readBytes(root + "/tls-up.bin"), big.subarray(0, 1 << 20)), "FTPS STOR byte-exact");
    rmRoot(src);
    const plain = await curl(["--list-only", base + "/"]);
    a.ok(plain.code !== 0, "a plaintext login is refused (530 before AUTH TLS)");
    const nos = await curl(["--ssl-reqd", "--cacert", cert.ca, "--no-sessionid", "-v", base + "/hello.txt"]);
    a.ok(nos.code !== 0 && nos.out.length === 0, "data TLS without session reuse is cut (522), no bytes: " + nos.code);
    const ctl = await curl(["--ftp-ssl-control", "--cacert", cert.ca, "-v", base + "/hello.txt"]);
    a.ok(ctl.code !== 0 && /< 521 |< 534 /.test(ctl.err), "a clear data channel is refused (521/534): " + ctl.code);
});

t.test("implicit FTPS (ftps://)", async (a) => {
    need(a);
    if (!cert) a.skip("openssl could not make a test certificate");
    isrv = server(root, { tls: "implicit", cert: cert.cert, key: cert.key });
    const r = await curl(["--cacert", cert.ca, `ftps://u:p@localhost:${isrv.port}/hello.txt`]);
    a.eq(r.code, 0, r.err);
    a.eq(td.decode(r.out), "hello world\n");
});

await t.run();

// covers: dyna:ftp.FtpServer
// test_ftp_server_commands.js -- RFC command matrix over a raw control connection: greeting, pre-login policy, FEAT (RFC 2389),
// SYST/HELP/NOOP/STAT, TYPE/STRU/MODE/ALLO, PWD/CWD/CDUP/MKD (257 quoting, RFC 959 Appendix II)/RMD/DELE/RNFR/RNTO, SIZE/MDTM/
// MLST (RFC 3659), MLSD/LIST/NLST over EPSV and PASV, REST STREAM, ASCII (TYPE A: CRLF out, CRLF->LF in), pipelined commands,
// Telnet IAC stripping, a too-long line, ABOR (426 then 226), STAT and QUIT mid-transfer, the 221 close.
import { suite } from "../lib/kit.js";
import { readFile, readBytes, exists, writeFile } from "dyna:file";
import { mkRoot, rmRoot, server, ctl, login, pasvPort, dataConn, latin1, bytes, pattern, sameBytes, sleep } from "./ftp_util.js";

const t = suite("test_ftp_server_commands");
let root = null, srv = null;
const big = pattern(6 << 20, 3);

t.before(() => {
    root = mkRoot({ "ascii.txt": "a\nb\r\nc", "big.bin": big, "q\"uote/f": "1" });
    srv = server(root, { limits: { loginDelayMs: 0, lineBytes: 512 } });
});
t.after(() => { if (srv) srv.close(); rmRoot(root); });

async function session() {
    const c = ctl(srv.port);
    await login(c);
    return c;
}

async function epsv(c) {
    const r = await c.cmd("EPSV");
    if (r.code !== 229) throw new Error("EPSV: " + r.raw);
    const d = dataConn(pasvPort(r.text));
    await d.ready;
    return d;
}

t.test("greeting, pre-login policy, unknown and malformed commands", async (a) => {
    const c = ctl(srv.port);
    await c.ready;
    a.eq((await c.reply()).code, 220);
    a.eq((await c.cmd("PWD")).code, 530, "PWD before login");
    a.eq((await c.cmd("RETR x")).code, 530);
    a.eq((await c.cmd("PASS p")).code, 503, "PASS before USER");
    a.eq((await c.cmd("FOO")).code, 500);
    a.eq((await c.cmd("ABCDE x")).code, 500, "5-letter verb");
    a.eq((await c.cmd("NOOP x")).code, 501, "NOOP takes no argument");
    a.eq((await c.cmd("USER")).code, 501, "USER needs an argument");
    a.eq((await c.cmd("noop")).code, 200, "verbs are case-insensitive");
    a.eq((await c.cmd("FEAT")).code, 211);
    a.eq((await c.cmd("X".repeat(600))).code, 500, "line over lineBytes");
    a.eq((await c.cmd("NOOP")).code, 200, "the connection survives a long line");
    a.eq((await c.cmd("QUIT")).code, 221);
    a.ok(await c.waitClose(), "closed after 221");
});

t.test("FEAT lists the RFC 2389 features; SYST, HELP, STAT, OPTS", async (a) => {
    const c = await session();
    const f = await c.cmd("FEAT");
    a.eq(f.code, 211);
    for (const k of [" EPSV\r\n", " MDTM\r\n", " PASV\r\n", " REST STREAM\r\n", " SIZE\r\n", " TVFS\r\n", " UTF8\r\n", " MLST "]) a.ok(f.raw.includes(k), "FEAT has" + k.trim());
    a.ok(!f.raw.includes("AUTH TLS"), "no AUTH TLS without tls");
    a.ok(!f.raw.includes("EPRT"), "no EPRT while activeMode is off");
    a.match((await c.cmd("SYST")).raw, /^215 UNIX Type: L8\r\n$/);
    a.eq((await c.cmd("HELP")).code, 214);
    a.eq((await c.cmd("STAT")).code, 211);
    a.eq((await c.cmd("OPTS UTF8 ON")).code, 200);
    a.eq((await c.cmd("OPTS MLST type;size;")).code, 200);
    a.eq((await c.cmd("OPTS BOGUS")).code, 501);
    c.close();
});

t.test("TYPE/STRU/MODE/ALLO and REST policy", async (a) => {
    const c = await session();
    a.eq((await c.cmd("TYPE I")).code, 200);
    a.eq((await c.cmd("TYPE A")).code, 200);
    a.eq((await c.cmd("TYPE A N")).code, 200);
    a.eq((await c.cmd("TYPE E")).code, 504);
    a.eq((await c.cmd("TYPE L 8")).code, 200);
    a.eq((await c.cmd("STRU F")).code, 200);
    a.eq((await c.cmd("STRU R")).code, 504);
    a.eq((await c.cmd("MODE S")).code, 200);
    a.eq((await c.cmd("MODE B")).code, 504);
    a.eq((await c.cmd("ALLO 100")).code, 202);
    a.eq((await c.cmd("TYPE I")).code, 200);
    a.eq((await c.cmd("REST 10")).code, 350);
    a.eq((await c.cmd("REST -1")).code, 501);
    a.eq((await c.cmd("REST 99999999999999999999")).code, 501);
    a.eq((await c.cmd("TYPE A")).code, 504, "TYPE A with a REST pending");
    a.eq((await c.cmd("PWD")).code, 257, "PWD clears REST");
    a.eq((await c.cmd("TYPE A")).code, 200);
    a.eq((await c.cmd("REST 1")).code, 504, "REST in TYPE A");
    a.eq((await c.cmd("SIZE hello.txt")).code, 550, "SIZE in TYPE A");
    c.close();
});

t.test("directory verbs: PWD/CWD/CDUP/MKD/RMD/RNFR/RNTO/DELE, 257 quoting", async (a) => {
    const c = await session();
    a.match((await c.cmd("PWD")).raw, /^257 "\/" /);
    a.eq((await c.cmd("CWD pub")).code, 250);
    a.match((await c.cmd("PWD")).raw, /^257 "\/pub" /);
    a.eq((await c.cmd("CDUP")).code, 250);
    a.match((await c.cmd("XPWD")).raw, /^257 "\/" /);
    a.eq((await c.cmd("CWD nope")).code, 550);
    a.eq((await c.cmd("CWD hello.txt")).code, 550, "CWD to a file");
    a.match((await c.cmd('MKD new"dir')).raw, /^257 "\/new""dir" /, "quote doubled");
    a.ok(exists(root + '/new"dir'));
    a.eq((await c.cmd('MKD new"dir')).code, 550, "MKD of an existing dir");
    a.eq((await c.cmd('RMD new"dir')).code, 250);
    a.ok(!exists(root + '/new"dir'));
    a.eq((await c.cmd("RNTO x")).code, 503, "RNTO without RNFR");
    a.eq((await c.cmd("RNFR hello.txt")).code, 350);
    a.eq((await c.cmd("RNTO pub/moved.txt")).code, 250);
    a.ok(exists(root + "/pub/moved.txt") && !exists(root + "/hello.txt"));
    a.eq((await c.cmd("RNFR pub/moved.txt")).code, 350);
    a.eq((await c.cmd("NOOP")).code, 200);
    a.eq((await c.cmd("RNTO hello.txt")).code, 503, "RNFR must be followed directly by RNTO");
    a.eq((await c.cmd("RNFR pub/moved.txt")).code, 350);
    a.eq((await c.cmd("RNTO hello.txt")).code, 250);
    a.eq((await c.cmd("DELE pub")).code, 550, "DELE of a directory");
    a.eq((await c.cmd("RMD pub")).code, 550, "RMD of a non-empty directory");
    writeFile(root + "/gone.txt", "g");
    a.eq((await c.cmd("DELE gone.txt")).code, 250);
    a.eq((await c.cmd("DELE gone.txt")).code, 550);
    c.close();
});

t.test("SIZE, MDTM and MLST facts (RFC 3659)", async (a) => {
    const c = await session();
    a.eq((await c.cmd("TYPE I")).code, 200);
    a.match((await c.cmd("SIZE hello.txt")).raw, /^213 12\r\n$/);
    a.eq((await c.cmd("SIZE pub")).code, 550, "SIZE of a directory");
    a.match((await c.cmd("MDTM hello.txt")).raw, /^213 \d{14}\r\n$/);
    const m = await c.cmd("MLST hello.txt");
    a.eq(m.code, 250);
    a.match(m.raw, /^250-.*\r\n type=file;size=12;modify=\d{14};perm=[adfrw]+;unique=[0-9a-f]+U[0-9a-f]+; \/hello\.txt\r\n250 /);
    a.match((await c.cmd("MLST")).raw, /type=cdir;.* \/\r\n/);
    c.close();
});

t.test("LIST, NLST and MLSD over EPSV and PASV", async (a) => {
    const c = await session();
    let d = await epsv(c);
    a.eq((await c.cmd("MLSD")).code, 150);
    const ml = latin1(await d.done);
    a.eq((await c.reply()).code, 226);
    a.match(ml, /^type=file;size=12;modify=\d{14};perm=[a-z]+;unique=\w+; hello\.txt\r\n/m);
    a.match(ml, /^type=dir;.* pub\r\n/m);
    a.ok(!/ \.\.?\r\n/.test(ml), "no . or .. entries");
    const r = await c.cmd("PASV");
    a.eq(r.code, 227);
    a.match(r.text, /\(127,0,0,1,\d+,\d+\)/);
    d = dataConn(pasvPort(r.text));
    await d.ready;
    a.eq((await c.cmd("NLST pub")).code, 150);
    a.eq(latin1(await d.done), "a.bin\r\n");
    a.eq((await c.reply()).code, 226);
    d = await epsv(c);
    a.eq((await c.cmd("LIST -la")).code, 150);
    a.match(latin1(await d.done), / hello\.txt\r\n/);
    a.eq((await c.reply()).code, 226);
    a.eq((await c.cmd("MLSD hello.txt")).code, 501, "MLSD of a file");
    a.eq((await c.cmd("LIST")).code, 425, "no data connection set up");
    c.close();
});

t.test("RETR with REST, STOR, APPE over raw data connections", async (a) => {
    const c = await session();
    a.eq((await c.cmd("TYPE I")).code, 200);
    let d = await epsv(c);
    a.eq((await c.cmd("REST 6")).code, 350);
    a.eq((await c.cmd("RETR hello.txt")).code, 150);
    a.eq(latin1(await d.done), "world\n");
    a.eq((await c.reply()).code, 226);
    d = await epsv(c);
    a.eq((await c.cmd("REST 13")).code, 350);
    a.eq((await c.cmd("RETR hello.txt")).code, 554, "REST past EOF");
    d.close();
    d = await epsv(c);
    a.eq((await c.cmd("STOR up.txt")).code, 150);
    d.send(bytes("0123456789"));
    await sleep(30);
    d.close();
    a.eq((await c.reply()).code, 226);
    a.eq(readFile(root + "/up.txt"), "0123456789");
    d = await epsv(c);
    a.eq((await c.cmd("REST 4")).code, 350);
    a.eq((await c.cmd("STOR up.txt")).code, 150);
    d.send(bytes("xy"));
    await sleep(30);
    d.close();
    a.eq((await c.reply()).code, 226);
    a.eq(readFile(root + "/up.txt"), "0123xy", "STOR with REST truncates at the offset");
    d = await epsv(c);
    a.eq((await c.cmd("APPE up.txt")).code, 150);
    d.send(bytes("++"));
    await sleep(30);
    d.close();
    a.eq((await c.reply()).code, 226);
    a.eq(readFile(root + "/up.txt"), "0123xy++");
    a.eq((await c.cmd("RETR pub")).code, 550, "RETR of a directory");
    c.close();
});

t.test("TYPE A: LF becomes CRLF on RETR; CRLF becomes LF on STOR", async (a) => {
    const c = await session();
    a.eq((await c.cmd("TYPE A")).code, 200);
    let d = await epsv(c);
    a.eq((await c.cmd("RETR ascii.txt")).code, 150);
    a.eq(latin1(await d.done), "a\r\nb\r\nc");
    a.eq((await c.reply()).code, 226);
    d = await epsv(c);
    a.eq((await c.cmd("STOR asc-up.txt")).code, 150);
    d.send(bytes("x\r\ny\rz\r"));
    await sleep(20);
    d.send(bytes("\nw\r\n"));
    await sleep(30);
    d.close();
    a.eq((await c.reply()).code, 226);
    a.eq(readFile(root + "/asc-up.txt"), "x\ny\rz\nw\n", "CRLF split across segments still folds");
    c.close();
});

t.test("pipelined commands in one segment and Telnet IAC are handled in order", async (a) => {
    const c = await session();
    c.send("NOOP\r\nPWD\r\nSYST\r\n");
    a.eq((await c.reply()).code, 200);
    a.eq((await c.reply()).code, 257);
    a.eq((await c.reply()).code, 215);
    c.send(bytes("\xff\xf4\xff\xf2NO\xff\xfb\x01OP\r\n"));
    a.eq((await c.reply()).code, 200, "IAC IP, IAC DM and WILL ECHO are stripped");
    c.send(bytes("NOOP\rX\r\n"));
    a.eq((await c.reply()).code, 500, "bare CR is a syntax error");
    c.close();
});

t.test("ABOR mid-transfer gives 426 then 226; STAT mid-transfer gives 213; QUIT waits for the transfer", async (a) => {
    const c = await session();
    a.eq((await c.cmd("TYPE I")).code, 200);
    let d = await epsv(c);
    a.eq((await c.cmd("STOR slow.bin")).code, 150);
    d.send(bytes("abc"));
    await sleep(30);
    c.send("STAT\r\n");
    a.match((await c.reply()).raw, /^213 /, "STAT during a transfer");
    c.send(bytes("\xff\xf4\xff\xf2ABOR\r\n"));
    a.eq((await c.reply()).code, 426);
    a.eq((await c.reply()).code, 226);
    a.eq((await c.cmd("NOOP")).code, 200, "control channel fine after ABOR");
    d.close();
    d = await epsv(c);
    a.eq((await c.cmd("STOR q.bin")).code, 150);
    d.send(bytes("data"));
    c.send("QUIT\r\n");
    await sleep(50);
    a.ok(!c.closed, "QUIT during an upload waits for it");
    d.close();
    a.eq((await c.reply()).code, 226);
    a.eq((await c.reply()).code, 221);
    a.ok(await c.waitClose());
    a.eq(readFile(root + "/q.bin"), "data");
});

t.test("a big RETR is byte-exact and a command sent mid-transfer is answered after 226", async (a) => {
    const c = await session();
    a.eq((await c.cmd("TYPE I")).code, 200);
    const d = await epsv(c);
    a.eq((await c.cmd("RETR big.bin")).code, 150);
    c.send("PWD\r\n");
    a.ok(sameBytes(await d.done, big), "6 MiB byte-exact");
    a.eq((await c.reply()).code, 226);
    a.eq((await c.reply()).code, 257, "held command after 226");
    c.close();
});

await t.run();

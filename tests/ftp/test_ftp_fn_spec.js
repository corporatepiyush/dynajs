// covers: contract dyna:ftp.* -- function-level spec for FtpServer and FtpClient transfers, FTPS, hooks, and options
import { describeModule, verify } from "dyna:test";
import { FtpServer, FtpClient } from "dyna:ftp";
import { TCPServer } from "dyna:net";
import { makeTempDir, makeDir, writeFile, readFile, removeAll, exists } from "dyna:file";
import { testCert } from "../lib/services.js";

const m = describeModule("dyna:ftp");
const te = new TextEncoder();
const td = new TextDecoder();

// ============================================================================
// Temp Directory & Raw Control / Active Data Helpers (127.0.0.1:0)
// ============================================================================

let sharedRoot = null;
let sharedLocal = null;
let sharedCert = null;

function toBytes(s) {
    const u = new Uint8Array(s.length);
    for (let i = 0; i < s.length; i++) u[i] = s.charCodeAt(i) & 0xff;
    return u;
}

function fromLatin1(u8) {
    let s = "";
    for (let i = 0; i < u8.length; i++) s += String.fromCharCode(u8[i]);
    return s;
}

function rawFtpCtl(port) {
    let buf = "";
    let closed = false;
    let waiter = null;
    let conn = null;
    const replies = [];
    const ready = new Promise((res, rej) => {
        TCPServer.connect({ host: "127.0.0.1", port, connectTimeoutMs: 4000 }, {
            connect: (c, err) => {
                if (!c) rej(new Error("connect failed: " + err));
                else {
                    conn = c;
                    res();
                }
            },
            data: (c, chunk) => {
                buf += fromLatin1(chunk);
                parse();
            },
            close: () => {
                closed = true;
                parse();
            },
        });
    });

    function parse() {
        for (;;) {
            const match = /^(\d{3})([ -])/.exec(buf);
            if (!match) break;
            if (match[2] === " ") {
                const end = buf.indexOf("\r\n");
                if (end < 0) break;
                replies.push({ code: +match[1], text: buf.slice(4, end), raw: buf.slice(0, end + 2) });
                buf = buf.slice(end + 2);
            } else {
                const re = new RegExp("\\r\\n" + match[1] + " [^\\r]*\\r\\n");
                const mm = re.exec(buf);
                if (!mm) break;
                const end = mm.index + mm[0].length;
                const raw = buf.slice(0, end);
                replies.push({ code: +match[1], text: raw.slice(4, raw.length - 2), raw });
                buf = buf.slice(end);
            }
        }
        if (waiter && (replies.length || closed)) {
            const w = waiter;
            waiter = null;
            w();
        }
    }

    const api = {
        ready,
        send(s) { conn.write(toBytes(s)); },
        async reply(ms = 5000) {
            const deadline = Date.now() + ms;
            while (!replies.length) {
                if (closed) return { code: 0, text: "closed", raw: "" };
                const remain = Math.max(1, deadline - Date.now());
                let tm = null;
                await new Promise((res) => {
                    waiter = res;
                    tm = setTimeout(() => {
                        if (waiter === res) {
                            waiter = null;
                            res();
                        }
                    }, remain);
                });
                clearTimeout(tm);
                if (!replies.length && Date.now() >= deadline) {
                    return { code: -1, text: "timeout", raw: buf };
                }
            }
            return replies.shift();
        },
        async cmd(line, ms = 5000) {
            api.send(line + "\r\n");
            return api.reply(ms);
        },
        close() {
            if (conn && !closed) {
                try { conn.close(); } catch (_) {}
            }
        },
    };
    return api;
}

function parsePasvPort(text) {
    const epsv = /\(\|\|\|(\d+)\|\)/.exec(text);
    if (epsv) return +epsv[1];
    const pasv = /(\d+),(\d+),(\d+),(\d+),(\d+),(\d+)/.exec(text);
    return pasv ? +pasv[5] * 256 + +pasv[6] : 0;
}

function readPassiveData(port) {
    return new Promise((resolve, reject) => {
        const chunks = [];
        let conn = null;
        let settled = false;
        const tm = setTimeout(() => {
            if (!settled) {
                settled = true;
                if (conn) try { conn.close(); } catch (_) {}
                reject(new Error("passive data timeout"));
            }
        }, 5000);
        TCPServer.connect({ host: "127.0.0.1", port, connectTimeoutMs: 4000 }, {
            connect: (c, err) => {
                if (!c) {
                    settled = true;
                    clearTimeout(tm);
                    reject(new Error("data connect failed: " + err));
                } else {
                    conn = c;
                }
            },
            data: (c, chunk) => {
                chunks.push(new Uint8Array(chunk));
            },
            close: () => {
                if (settled) return;
                settled = true;
                clearTimeout(tm);
                let total = 0;
                for (const ch of chunks) total += ch.length;
                const out = new Uint8Array(total);
                let off = 0;
                for (const ch of chunks) {
                    out.set(ch, off);
                    off += ch.length;
                }
                resolve(out);
            },
        });
    });
}

function makePlainServer(extra = {}) {
    const srv = new FtpServer({
        host: "127.0.0.1",
        port: 0,
        name: "dyna-spec-ftp",
        tls: "none",
        onAuth: (session, login) => {
            if (login.user === "rw" && login.password === "pass") {
                return { root: sharedRoot, perms: "elradfmw" };
            }
            if (login.user === "ro" && login.password === "pass") {
                return { root: sharedRoot };
            }
            return false;
        },
        ...extra,
        limits: { loginDelayMs: 0, ...(extra.limits || {}) },
    });
    srv.listen();
    return srv;
}

m.beforeAll(() => {
    sharedRoot = String(makeTempDir("ftp-spec-root"));
    sharedLocal = String(makeTempDir("ftp-spec-local"));
    makeDir(sharedRoot + "/sub");
    writeFile(sharedRoot + "/hello.txt", "hello world\n");
    writeFile(sharedRoot + "/sub/data.bin", new Uint8Array([10, 20, 30, 40, 50, 60]));
    writeFile(sharedRoot + "/empty.bin", new Uint8Array(0));
    sharedCert = testCert();
});

m.afterAll(() => {
    if (sharedRoot) {
        try { removeAll(sharedRoot); } catch (_) {}
        sharedRoot = null;
    }
    if (sharedLocal) {
        try { removeAll(sharedLocal); } catch (_) {}
        sharedLocal = null;
    }
    if (sharedCert && sharedCert.dir) {
        try { removeAll(sharedCert.dir); } catch (_) {}
        sharedCert = null;
    }
});

// ============================================================================
// FtpServer
// ============================================================================

m.cls("FtpServer", (c) => {
    c.fn("constructor", (t) => {
        t.it("accepts full plain option bag including limits and dyna", (a) => {
            const srv = new FtpServer({
                host: "127.0.0.1",
                port: 0,
                name: "custom-banner",
                tls: "none",
                activeMode: true,
                passivePorts: [40000, 40100],
                passiveAddress: "127.0.0.1",
                strictDataPeer: true,
                onAuth: () => ({ root: sharedRoot, perms: "elr" }),
                onCommand: () => true,
                limits: {
                    maxConnections: 10,
                    maxPerIp: 4,
                    maxLoginFailures: 2,
                    loginDelayMs: 0,
                    idleTimeoutMs: 5000,
                    dataTimeoutMs: 5000,
                    bandwidth: 0,
                    lineBytes: 1024,
                    listBytes: 65536,
                },
                dyna: { sendfile: false },
            });
            try {
                a.expect(srv).toBeInstanceOf(FtpServer);
                a.expect(srv.closed).toBe(false);
            } finally {
                srv.close();
            }
        });

        t.it("rejects missing onAuth, unknown keys, bad TLS combos, and out-of-range limits", (a) => {
            verify.rejectsAll(a, (opts) => {
                const s = new FtpServer(opts);
                s.close();
            }, [
                {},
                { onAuth: "not-a-fn" },
                { onAuth: () => false, bogusKey: 1 },
                { onAuth: () => false, name: "bad\r\nline" },
                { onAuth: () => false, name: "bad\0nul" },
                { onAuth: () => false, tls: "none", requireTls: true },
                { onAuth: () => false, tls: "explicit" },
                { onAuth: () => false, tls: "implicit" },
                { onAuth: () => false, dyna: { unknownMeta: true } },
                { onAuth: () => false, meta: { sendfile: false } },
            ], TypeError);

            verify.rejectsAll(a, (opts) => {
                const s = new FtpServer({ onAuth: () => false, ...opts });
                s.close();
            }, [
                { tls: "bogus" },
                { passivePorts: [80, 100] },
                { passivePorts: [5000, 4000] },
                { limits: { maxConnections: 0 } },
                { limits: { maxPerIp: 0 } },
                { limits: { maxLoginFailures: 0 } },
                { limits: { loginDelayMs: -1 } },
                { limits: { idleTimeoutMs: 500 } },
                { limits: { dataTimeoutMs: 500 } },
                { limits: { lineBytes: 100 } },
                { limits: { listBytes: 100 } },
            ], RangeError);
        });

        t.it("survives hostile arguments without crashing", (a) => {
            verify.hostileArgs(a, (arg) => {
                const s = new FtpServer(arg);
                s.close();
            });
        });
    });

    c.fn("listen", (t) => {
        t.it("binds ephemeral port 0 and throws TypeError when called twice", (a) => {
            const srv = new FtpServer({
                host: "127.0.0.1",
                port: 0,
                onAuth: () => false,
            });
            try {
                const p = srv.listen();
                a.expect(typeof p).toBe("number");
                a.expect(p).toBeGreaterThan(0);
                a.expect(srv.port).toBe(p);
                a.expect(() => srv.listen()).toThrow(TypeError);
            } finally {
                srv.close();
            }
        });
    });

    c.fn("port", (t) => {
        t.it("exposes bound ephemeral port after listen()", (a) => {
            const srv = makePlainServer();
            try {
                a.expect(srv.port).toBeGreaterThan(0);
                a.expect(srv.port).toBeLessThanOrEqual(65535);
            } finally {
                srv.close();
            }
        });
    });

    c.fn("stats", (t) => {
        t.it("tracks connections, logins, loginFailures, hookErrors, and file transfers", async (a) => {
            let throwNext = false;
            const seenCmds = [];
            const srv = makePlainServer({
                onAuth: async (session, login) => {
                    a.expect(typeof session.id).toBe("number");
                    a.expect(typeof session.remoteAddress).toBe("string");
                    a.expect(typeof session.remotePort).toBe("number");
                    a.expect(session.tls).toBe(false);
                    if (login.user === "boom") throw new Error("auth-hook-fail");
                    if (login.user === "rw" && login.password === "pass") {
                        return { root: sharedRoot, perms: "elradfmw" };
                    }
                    return false;
                },
                onCommand: (session, cmd) => {
                    seenCmds.push({ user: session.user, command: cmd.command, path: cmd.path });
                    if (throwNext) {
                        throwNext = false;
                        throw new Error("cmd-hook-fail");
                    }
                    if (cmd.command === "DELE" && cmd.path === "/blocked.txt") {
                        return { code: 553, message: "Blocked by policy" };
                    }
                    if (cmd.command === "MKD" && cmd.path === "/denied-dir") {
                        return false;
                    }
                    return true;
                },
            });
            const cBad = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "boom",
                password: "x",
                tls: "none",
            });
            const cOk = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "none",
            });
            try {
                await a.rejects(() => cBad.connect());
                await cOk.connect();
                await cOk.download("hello.txt");
                await cOk.upload("stats-up.txt", te.encode("abcde"));
                await a.rejects(() => cOk.remove("blocked.txt"), /Blocked by policy/);
                await a.rejects(() => cOk.mkdir("denied-dir"));
                throwNext = true;
                await a.rejects(() => cOk.pwd());
                await cOk.remove("stats-up.txt");
                await cOk.quit();

                const st = srv.stats();
                a.expect(typeof st.connections).toBe("number");
                a.expect(st.sessions).toBeGreaterThanOrEqual(2);
                a.expect(st.logins).toBeGreaterThanOrEqual(1);
                a.expect(st.loginFailures).toBeGreaterThanOrEqual(1);
                a.expect(st.hookErrors).toBeGreaterThanOrEqual(2);
                a.expect(st.filesOut).toBeGreaterThanOrEqual(1);
                a.expect(st.bytesOut).toBeGreaterThanOrEqual(12);
                a.expect(st.filesIn).toBeGreaterThanOrEqual(1);
                a.expect(st.bytesIn).toBeGreaterThanOrEqual(5);
                a.expect(typeof st.refused).toBe("number");
                a.expect(typeof st.jobs).toBe("number");
                a.expect(seenCmds.some((x) => x.user === "rw" && x.command === "RETR")).toBe(true);
            } finally {
                cBad.close();
                cOk.close();
                srv.close();
            }
        });
    });

    c.fn("activeAndPassiveWire", (t) => {
        t.it("handles passive LIST/RETR and active EPRT RETR over raw control connection", async (a) => {
            const srv = makePlainServer({ activeMode: true });
            const ctl = rawFtpCtl(srv.port);
            let activeListener = null;
            try {
                await ctl.ready;
                const greet = await ctl.reply();
                a.expect(greet.code).toBe(220);
                a.expect(greet.text).toContain("dyna-spec-ftp");

                a.expect((await ctl.cmd("USER rw")).code).toBe(331);
                a.expect((await ctl.cmd("PASS pass")).code).toBe(230);
                a.expect((await ctl.cmd("TYPE I")).code).toBe(200);

                // Passive LIST via EPSV
                const epsv = await ctl.cmd("EPSV");
                a.expect(epsv.code).toBe(229);
                const listDataPromise = readPassiveData(parsePasvPort(epsv.text));
                a.expect((await ctl.cmd("LIST")).code).toBe(150);
                const listBytes = await listDataPromise;
                a.expect((await ctl.reply()).code).toBe(226);
                a.expect(td.decode(listBytes)).toContain("hello.txt");

                // Active RETR via EPRT
                const activeChunks = [];
                let activeResolve = null;
                const activeDone = new Promise((res) => { activeResolve = res; });
                activeListener = new TCPServer({ port: 0 });
                activeListener.start({
                    data: (conn, chunk) => { activeChunks.push(new Uint8Array(chunk)); },
                    close: () => {
                        let total = 0;
                        for (const ch of activeChunks) total += ch.length;
                        const out = new Uint8Array(total);
                        let off = 0;
                        for (const ch of activeChunks) {
                            out.set(ch, off);
                            off += ch.length;
                        }
                        if (activeResolve) activeResolve(out);
                    },
                });
                const eprt = await ctl.cmd("EPRT |1|127.0.0.1|" + activeListener.port + "|");
                a.expect(eprt.code).toBe(200);
                a.expect((await ctl.cmd("RETR hello.txt")).code).toBe(150);
                const gotActive = await activeDone;
                a.expect((await ctl.reply()).code).toBe(226);
                a.expect(td.decode(gotActive)).toBe("hello world\n");

                a.expect((await ctl.cmd("QUIT")).code).toBe(221);
            } finally {
                if (activeListener) try { activeListener.close(); } catch (_) {}
                ctl.close();
                srv.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, and closed idempotently", (a) => {
            const s1 = makePlainServer();
            a.expect(s1.closed).toBe(false);
            s1.close();
            a.expect(s1.closed).toBe(true);
            s1.close();
            a.expect(s1.closed).toBe(true);

            const s2 = makePlainServer();
            s2.dispose();
            a.expect(s2.closed).toBe(true);

            const s3 = makePlainServer();
            s3[Symbol.dispose]();
            a.expect(s3.closed).toBe(true);
        });
    });
});

// ============================================================================
// FtpClient
// ============================================================================

m.cls("FtpClient", (c) => {
    c.fn("constructor", (t) => {
        t.it("accepts valid option bags and rejects invalid keys, types, and limits", (a) => {
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: 2121,
                user: "u",
                password: "p",
                tls: "none",
                timeoutMs: 5000,
                limits: { listBytes: 65536, downloadBytes: 1024 * 1024 },
            });
            try {
                a.expect(cli).toBeInstanceOf(FtpClient);
                a.expect(cli.closed).toBe(false);
            } finally {
                cli.close();
            }

            verify.rejectsAll(a, (opts) => {
                const cl = new FtpClient(opts);
                cl.close();
            }, [
                {},
                { host: 123 },
                { host: "127.0.0.1", unknownOpt: true },
                { host: "127.0.0.1\r\n" },
                { host: "127.0.0.1", user: "a\nb" },
                { host: "127.0.0.1", password: "a\0b" },
                { host: "127.0.0.1", tls: "bogus" },
                { host: "127.0.0.1", limits: { unknownLimit: 1 } },
            ], TypeError);

            verify.rejectsAll(a, (opts) => {
                const cl = new FtpClient({ host: "127.0.0.1", ...opts });
                cl.close();
            }, [
                { host: "" },
                { port: 0 },
                { port: 70000 },
                { timeoutMs: 0 },
                { limits: { listBytes: 512 } },
                { limits: { downloadBytes: -1 } },
            ], RangeError);

            verify.hostileArgs(a, (arg) => {
                const cl = new FtpClient(arg);
                cl.close();
            });
        });
    });

    c.fn("connect", (t) => {
        t.it("connects over plain FTP and rejects double connect and plaintext fallback", async (a) => {
            const srv = makePlainServer();
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "none",
            });
            const tlsCli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "explicit",
            });
            try {
                await cli.connect();
                await a.rejects(() => cli.connect());
                // Explicit TLS must refuse a plaintext-only server without downgrading
                await a.rejects(() => tlsCli.connect());
            } finally {
                cli.close();
                tlsCli.close();
                srv.close();
            }
        });

        t.it("connects over explicit and implicit FTPS with pinned CA and servername", async (a) => {
            if (!sharedCert) a.skip("openssl test certificate unavailable");
            const expSrv = makePlainServer({
                tls: "explicit",
                cert: sharedCert.cert,
                key: sharedCert.key,
                requireTls: true,
                requireProtP: true,
                requireSessionReuse: true,
            });
            const impSrv = makePlainServer({
                tls: "implicit",
                cert: sharedCert.cert,
                key: sharedCert.key,
                requireProtP: true,
                requireSessionReuse: true,
            });
            const expCli = new FtpClient({
                host: "127.0.0.1",
                port: expSrv.port,
                user: "rw",
                password: "pass",
                tls: "explicit",
                ca: sharedCert.ca,
                servername: "localhost",
            });
            const impCli = new FtpClient({
                host: "127.0.0.1",
                port: impSrv.port,
                user: "rw",
                password: "pass",
                tls: "implicit",
                ca: sharedCert.ca,
                servername: "localhost",
            });
            try {
                await expCli.connect();
                a.expect(td.decode(await expCli.download("hello.txt"))).toBe("hello world\n");
                await expCli.quit();

                await impCli.connect();
                a.expect(td.decode(await impCli.download("hello.txt"))).toBe("hello world\n");
                await impCli.quit();
            } finally {
                expCli.close();
                impCli.close();
                expSrv.close();
                impSrv.close();
            }
        });
    });

    c.fn("list", (t) => {
        t.it("lists entries via MLSD with metadata and drops dot entries", async (a) => {
            const srv = makePlainServer();
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "none",
            });
            try {
                await cli.connect();
                const entries = await cli.list();
                const names = entries.map((e) => e.name);
                a.expect(names).toContain("hello.txt");
                a.expect(names).toContain("sub");
                a.expect(names).not.toContain(".");
                a.expect(names).not.toContain("..");

                const subEntries = await cli.list("/sub");
                const binEntry = subEntries.find((e) => e.name === "data.bin");
                a.expect(binEntry).toBeDefined();
                a.expect(binEntry.type).toBe("file");
                a.expect(binEntry.size).toBe(6);
                a.expect(typeof binEntry.modified).toBe("number");
            } finally {
                cli.close();
                srv.close();
            }
        });
    });

    c.fn("stat", (t) => {
        t.it("returns MLST metadata for files and directories", async (a) => {
            const srv = makePlainServer();
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "none",
            });
            try {
                await cli.connect();
                const fStat = await cli.stat("hello.txt");
                a.expect(fStat.type).toBe("file");
                a.expect(fStat.size).toBe(12);
                const dStat = await cli.stat("/sub");
                a.expect(dStat.type).toBe("dir");
                await a.rejects(() => cli.stat("does-not-exist"));
            } finally {
                cli.close();
                srv.close();
            }
        });
    });

    c.fn("size", (t) => {
        t.it("returns byte length of remote files", async (a) => {
            const srv = makePlainServer();
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "none",
            });
            try {
                await cli.connect();
                a.expect(await cli.size("hello.txt")).toBe(12);
                a.expect(await cli.size("/sub/data.bin")).toBe(6);
                a.expect(await cli.size("empty.bin")).toBe(0);
            } finally {
                cli.close();
                srv.close();
            }
        });
    });

    c.fn("pwd", (t) => {
        t.it("returns current remote directory and tracks cd()", async (a) => {
            const srv = makePlainServer();
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "none",
            });
            try {
                await cli.connect();
                a.expect(await cli.pwd()).toBe("/");
                await cli.cd("/sub");
                a.expect(await cli.pwd()).toBe("/sub");
                await cli.cd("..");
                a.expect(await cli.pwd()).toBe("/");
            } finally {
                cli.close();
                srv.close();
            }
        });
    });

    c.fn("cd", (t) => {
        t.it("changes directory and rejects nonexistent paths", async (a) => {
            const srv = makePlainServer();
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "none",
            });
            try {
                await cli.connect();
                await cli.cd("sub");
                a.expect(await cli.pwd()).toBe("/sub");
                await a.rejects(() => cli.cd("/missing-dir"));
            } finally {
                cli.close();
                srv.close();
            }
        });
    });

    c.fn("mkdir", (t) => {
        t.it("creates and removes directories with mkdir() and rmdir()", async (a) => {
            const srv = makePlainServer();
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "none",
            });
            try {
                await cli.connect();
                await cli.mkdir("new-dir");
                a.expect(exists(sharedRoot + "/new-dir")).toBe(true);
                await cli.rmdir("new-dir");
                a.expect(exists(sharedRoot + "/new-dir")).toBe(false);
            } finally {
                cli.close();
                srv.close();
            }
        });
    });

    c.fn("rmdir", (t) => {
        t.it("rejects removing nonexistent directories", async (a) => {
            const srv = makePlainServer();
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "none",
            });
            try {
                await cli.connect();
                await a.rejects(() => cli.rmdir("no-such-dir"));
            } finally {
                cli.close();
                srv.close();
            }
        });
    });

    c.fn("rename", (t) => {
        t.it("renames and removes remote files with rename() and remove()", async (a) => {
            const srv = makePlainServer();
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "none",
            });
            try {
                await cli.connect();
                await cli.upload("orig.txt", te.encode("rename-me"));
                await cli.rename("orig.txt", "renamed.txt");
                a.expect(exists(sharedRoot + "/orig.txt")).toBe(false);
                a.expect(exists(sharedRoot + "/renamed.txt")).toBe(true);
                await cli.remove("renamed.txt");
                a.expect(exists(sharedRoot + "/renamed.txt")).toBe(false);
            } finally {
                cli.close();
                srv.close();
            }
        });
    });

    c.fn("remove", (t) => {
        t.it("rejects removing missing files or when read-only", async (a) => {
            const srv = makePlainServer();
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "ro",
                password: "pass",
                tls: "none",
            });
            try {
                await cli.connect();
                await a.rejects(() => cli.remove("hello.txt"));
            } finally {
                cli.close();
                srv.close();
            }
        });
    });

    c.fn("download", (t) => {
        t.it("downloads full and offset-resumed bytes", async (a) => {
            const srv = makePlainServer();
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "none",
            });
            try {
                await cli.connect();
                const full = await cli.download("hello.txt");
                a.expect(full).toBeInstanceOf(Uint8Array);
                a.expect(td.decode(full)).toBe("hello world\n");

                const tail = await cli.download("hello.txt", { offset: 6 });
                a.expect(td.decode(tail)).toBe("world\n");

                const empty = await cli.download("empty.bin");
                a.expect(empty.length).toBe(0);
            } finally {
                cli.close();
                srv.close();
            }
        });
    });

    c.fn("downloadFile", (t) => {
        t.it("downloads to local file and supports resume", async (a) => {
            const srv = makePlainServer();
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "none",
            });
            const localPath = sharedLocal + "/dl.txt";
            try {
                await cli.connect();
                const n1 = await cli.downloadFile("hello.txt", localPath);
                a.expect(n1).toBe(12);
                a.expect(td.decode(readFile(localPath, { bytes: true }))).toBe("hello world\n");

                // Write partial prefix and resume
                writeFile(localPath, "hello ");
                const n2 = await cli.downloadFile("hello.txt", localPath, { resume: true });
                a.expect(n2).toBe(6);
                a.expect(td.decode(readFile(localPath, { bytes: true }))).toBe("hello world\n");
            } finally {
                cli.close();
                srv.close();
            }
        });
    });

    c.fn("upload", (t) => {
        t.it("uploads buffers with STOR, offset REST, and APPE append", async (a) => {
            const srv = makePlainServer();
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "none",
            });
            try {
                await cli.connect();
                a.expect(await cli.upload("up.txt", te.encode("abcdef"))).toBe(6);
                a.expect(await cli.upload("up.txt", te.encode("XY"), { offset: 2 })).toBe(2);
                a.expect(await cli.upload("up.txt", te.encode("!").buffer, { append: true })).toBe(1);
                a.expect(td.decode(await cli.download("up.txt"))).toBe("abXY!");
                await cli.remove("up.txt");
            } finally {
                cli.close();
                srv.close();
            }
        });
    });

    c.fn("uploadFile", (t) => {
        t.it("uploads local file and supports resume via APPE", async (a) => {
            const srv = makePlainServer();
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "none",
            });
            const srcPath = sharedLocal + "/up-src.txt";
            writeFile(srcPath, "0123456789");
            try {
                await cli.connect();
                a.expect(await cli.uploadFile(srcPath, "up-file.txt")).toBe(10);
                a.expect(td.decode(await cli.download("up-file.txt"))).toBe("0123456789");

                // Truncate remote and resume
                writeFile(sharedRoot + "/up-file.txt", "0123");
                a.expect(await cli.uploadFile(srcPath, "up-file.txt", { resume: true })).toBe(6);
                a.expect(td.decode(await cli.download("up-file.txt"))).toBe("0123456789");
                await cli.remove("up-file.txt");
            } finally {
                cli.close();
                srv.close();
            }
        });
    });

    c.fn("quit", (t) => {
        t.it("sends QUIT cleanly and rejects subsequent commands with FTP_CLOSED", async (a) => {
            const srv = makePlainServer();
            const cli = new FtpClient({
                host: "127.0.0.1",
                port: srv.port,
                user: "rw",
                password: "pass",
                tls: "none",
            });
            try {
                await cli.connect();
                await cli.quit();
                let err = null;
                try {
                    await cli.pwd();
                } catch (e) {
                    err = e;
                }
                a.expect(err).not.toBeNull();
                a.expect(err.code).toBe("FTP_CLOSED");
            } finally {
                cli.close();
                srv.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, and prototype integrity", (a) => {
            const c1 = new FtpClient({ host: "127.0.0.1", port: 2121, tls: "none" });
            a.expect(c1.closed).toBe(false);
            c1.close();
            a.expect(c1.closed).toBe(true);
            c1.close();
            a.expect(c1.closed).toBe(true);

            const c2 = new FtpClient({ host: "127.0.0.1", port: 2121, tls: "none" });
            c2.dispose();
            a.expect(c2.closed).toBe(true);

            const c3 = new FtpClient({ host: "127.0.0.1", port: 2121, tls: "none" });
            c3[Symbol.dispose]();
            a.expect(c3.closed).toBe(true);

            verify.prototypeIntegrity(a, () => {
                const c4 = new FtpClient({ host: "127.0.0.1", port: 2121, tls: "none" });
                c4.close();
            });
        });
    });
});

m.run();

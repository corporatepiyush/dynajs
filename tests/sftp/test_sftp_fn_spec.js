// covers: contract dyna:sftp.* -- function-level spec for SFTPClient, SFTPServer, file/dir handles, chroot, allow hook
import { describeModule, verify } from "dyna:test";
import { SFTPClient, SFTPServer } from "dyna:sftp";
import { SSHClient, SSHServer } from "dyna:ssh";
import { ed25519Generate } from "dyna:crypto";
import { base64Encode } from "dyna:encoding";
import { makeTempDir, makeDir, removeAll, writeFile } from "dyna:file";

const m = describeModule("dyna:sftp");
const enc = new TextEncoder();
const dec = new TextDecoder();

let tmpRoot = "";
let seq = 0;

function concatBytes(...parts) {
    let total = 0;
    for (const p of parts) total += p.byteLength;
    const out = new Uint8Array(total);
    let off = 0;
    for (const p of parts) {
        out.set(p, off);
        off += p.byteLength;
    }
    return out;
}

class WireBuf {
    constructor() {
        this.parts = [];
    }
    u8(v) {
        this.parts.push(Uint8Array.of(v & 0xff));
        return this;
    }
    u32(v) {
        const b = new Uint8Array(4);
        new DataView(b.buffer).setUint32(0, v >>> 0, false);
        this.parts.push(b);
        return this;
    }
    raw(b) {
        this.parts.push(b instanceof Uint8Array ? b : new Uint8Array(b));
        return this;
    }
    str(v) {
        const b = typeof v === "string" ? enc.encode(v) : v;
        return this.u32(b.byteLength).raw(b);
    }
    done() {
        return concatBytes(...this.parts);
    }
}

function makeEd25519KeyPair() {
    const kp = ed25519Generate();
    const pubBlob = new WireBuf().str("ssh-ed25519").str(kp.publicKey).done();
    const body = new WireBuf()
        .u32(0x24681357)
        .u32(0x24681357)
        .str("ssh-ed25519")
        .str(kp.publicKey)
        .str(concatBytes(kp.privateKey, kp.publicKey))
        .str("sftp-spec")
        .done();
    const padLen = (8 - (body.byteLength % 8)) % 8;
    const priv = new WireBuf().raw(body);
    for (let i = 1; i <= padLen; i++) priv.u8(i);
    const full = new WireBuf()
        .raw(enc.encode("openssh-key-v1\0"))
        .str("none")
        .str("none")
        .str("")
        .u32(1)
        .str(pubBlob)
        .str(priv.done())
        .done();
    const privPem =
        "-----BEGIN OPENSSH PRIVATE KEY-----\n" +
        base64Encode(full) +
        "\n-----END OPENSSH PRIVATE KEY-----\n";
    const pubLine = "ssh-ed25519 " + base64Encode(pubBlob);
    return { privPem, pubLine };
}

function makePattern(n, seed) {
    const out = new Uint8Array(n);
    let x = (seed * 2654435761) >>> 0 || 1;
    for (let i = 0; i < n; i++) {
        x ^= x << 13;
        x >>>= 0;
        x ^= x >>> 17;
        x ^= x << 5;
        x >>>= 0;
        out[i] = x & 0xff;
    }
    return out;
}

let hostKey;
let userKey;

function startSftpHost(sftpOptsOrFn) {
    const id = ++seq;
    const base = tmpRoot + "/env_" + id;
    const root = base + "/root";
    const outside = base + "/outside";
    makeDir(root, { recursive: true, mode: 0o755 });
    makeDir(outside, { recursive: true, mode: 0o755 });
    writeFile(outside + "/secret.txt", "TOP-SECRET");
    writeFile(root + "/hello.txt", "hello sftp\n");

    const served = [];
    const srv = SSHServer.listen({
        hostKey: hostKey.privPem,
        authorizedKeys: userKey.pubLine + "\n",
        onSession: (sess) => {
            if (sess.type !== "subsystem" || sess.command !== "sftp") {
                sess.exit(1);
                return;
            }
            const opts = typeof sftpOptsOrFn === "function" ? sftpOptsOrFn(root, sess) : { root, ...sftpOptsOrFn };
            const p = SFTPServer.serve(sess, opts);
            p.then((res) => served.push(res));
            return p;
        },
    });
    const kh = base + "/kh";
    writeFile(kh, `[127.0.0.1]:${srv.port} ${hostKey.pubLine}\n`);
    return {
        root,
        outside,
        srv,
        served,
        async connect(sftpOptions) {
            const ssh = await SSHClient.connect({
                host: "127.0.0.1",
                port: srv.port,
                username: "alice",
                privateKey: userKey.privPem,
                knownHosts: kh,
            });
            try {
                const sftp = await SFTPClient.open(ssh, sftpOptions);
                return {
                    ssh,
                    sftp,
                    async close() {
                        try {
                            await sftp.close();
                        } catch {}
                        ssh.close();
                    },
                };
            } catch (e) {
                ssh.close();
                throw e;
            }
        },
        close() {
            srv.close();
        },
    };
}

m.beforeAll(() => {
    tmpRoot = String(makeTempDir("dyna_sftp_spec_"));
    hostKey = makeEd25519KeyPair();
    userKey = makeEd25519KeyPair();
});

m.afterAll(() => {
    if (tmpRoot) {
        try {
            removeAll(tmpRoot);
        } catch {}
    }
});

// ============================================================================
// SFTPClient
// ============================================================================

m.cls("SFTPClient", (c) => {
    c.fn("constructor", (t) => {
        t.it("is private and throws TypeError on direct construction", (a) => {
            a.expect(() => new SFTPClient()).toThrow(TypeError);
            a.expect(() => SFTPClient()).toThrow(TypeError);
        });
    });

    c.fn("open", (t) => {
        t.it("opens an SFTP v3 session with dyna options and validates arguments", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect({
                    dyna: { maxInflight: 16, chunkBytes: 4096 },
                });
                try {
                    a.expect(conn.sftp).toBeInstanceOf(SFTPClient);
                    a.expect(conn.sftp.version).toBeGreaterThanOrEqual(3);
                    const st = conn.sftp.stats;
                    a.expect(typeof st.requests).toBe("number");
                    a.expect(typeof st.bytesRead).toBe("number");
                    a.expect(typeof st.bytesWritten).toBe("number");
                    a.expect(typeof st.maxInflight).toBe("number");
                    a.expect(st.inflight).toBe(0);

                    verify.prototypeIntegrity(a, () => {
                        void conn.sftp.version;
                        void conn.sftp.stats;
                    });
                } finally {
                    await conn.close();
                }

                // Invalid first arg or option bag rejects synchronously with TypeError / RangeError
                verify.rejectsAll(a, (bad) => SFTPClient.open(bad), [
                    null,
                    undefined,
                    42,
                    "ssh",
                    {},
                ], TypeError);
                verify.hostileArgs(a, (x) => SFTPClient.open(x));

                const ssh = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: host.srv.port,
                    username: "alice",
                    privateKey: userKey.privPem,
                    knownHosts: tmpRoot + "/env_" + seq + "/kh",
                });
                try {
                    verify.rejectsAll(a, (bad) => SFTPClient.open(ssh, bad), [
                        { extra: 1 },
                        { dyna: { bogus: 1 } },
                        { dyna: { maxInflight: "16" } },
                    ], TypeError);
                    verify.rejectsAll(a, (bad) => SFTPClient.open(ssh, { dyna: bad }), [
                        { maxInflight: 0 },
                        { maxInflight: 1025 },
                        { chunkBytes: 512 },
                        { chunkBytes: 300000 },
                    ], RangeError);
                } finally {
                    ssh.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("stat", (t) => {
        t.it("returns SFTPAttrs for regular files, directories, and follows symlinks", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect();
                try {
                    const f = await conn.sftp.stat("/hello.txt");
                    a.expect(f.isFile).toBe(true);
                    a.expect(f.isDirectory).toBe(false);
                    a.expect(f.isSymbolicLink).toBe(false);
                    a.expect(f.size).toBe(11);
                    a.expect(typeof f.mode).toBe("number");
                    a.expect(typeof f.mtime).toBe("number");
                    a.expect(typeof f.atime).toBe("number");

                    const d = await conn.sftp.stat("/");
                    a.expect(d.isDirectory).toBe(true);
                    a.expect(d.isFile).toBe(false);

                    await conn.sftp.symlink("/hello.txt", "/link.txt");
                    const ls = await conn.sftp.stat("/link.txt");
                    a.expect(ls.isFile).toBe(true);
                    a.expect(ls.isSymbolicLink).toBe(false);

                    await a.rejects(() => conn.sftp.stat("/does-not-exist"), { message: /SFTP:/ });
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("lstat", (t) => {
        t.it("returns symlink attributes without following the link", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect();
                try {
                    await conn.sftp.symlink("/hello.txt", "/sym.txt");
                    const st = await conn.sftp.lstat("/sym.txt");
                    a.expect(st.isSymbolicLink).toBe(true);
                    a.expect(st.isFile).toBe(false);
                    a.expect(st.isDirectory).toBe(false);
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("writeFile", (t) => {
        t.it("takes string | BufferSource: any non-shared view or buffer is written as raw bytes, shared or non-buffer data is a TypeError", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect();
                try {
                    await conn.sftp.writeFile("/w1.bin", new Uint8Array([1, 2, 3]));
                    await conn.sftp.writeFile("/w2.bin", new Int16Array([1, 2]));
                    await conn.sftp.writeFile("/w3.bin", new DataView(new Uint8Array([9, 8, 7, 6]).buffer, 1, 2));
                    await conn.sftp.writeFile("/w4.bin", new ArrayBuffer(0));
                    a.expect((await conn.sftp.stat("/w2.bin")).size).toBe(4);
                    a.expect((await conn.sftp.stat("/w3.bin")).size).toBe(2);
                    a.expect((await conn.sftp.stat("/w4.bin")).size).toBe(0);
                    const refused = async (v) => { try { await conn.sftp.writeFile("/bad.bin", v); return false; } catch (e) { return e instanceof TypeError; } };
                    a.expect(await refused(new SharedArrayBuffer(4))).toBe(true);
                    a.expect(await refused(new Uint8Array(new SharedArrayBuffer(4)))).toBe(true);
                    a.expect(await refused(5)).toBe(true);
                    a.expect(await refused({ toString() { return "x"; } })).toBe(true);
                    const det = new ArrayBuffer(4);
                    det.transfer();
                    a.expect(await refused(det)).toBe(true);
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("setstat", (t) => {
        t.it("updates size, mode, and timestamps and rejects invalid attr bags", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect();
                try {
                    await conn.sftp.writeFile("/attrs.txt", "0123456789");
                    await conn.sftp.setstat("/attrs.txt", { size: 4, mode: 0o640, atime: 1700000000, mtime: 1700000100 });
                    const st = await conn.sftp.stat("/attrs.txt");
                    a.expect(st.size).toBe(4);
                    a.expect(st.mode & 0o777).toBe(0o640);
                    a.expect(st.mtime).toBe(1700000100);

                    verify.rejectsAll(a, (bad) => conn.sftp.setstat("/attrs.txt", bad), [
                        null,
                        undefined,
                        { unknownAttr: 1 },
                        { size: "4" },
                    ], TypeError);
                    a.expect(() => conn.sftp.setstat("/attrs.txt", { size: -1 })).toThrow(RangeError);
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("realpath", (t) => {
        t.it("resolves virtual paths and clamps .. inside the chroot root", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect();
                try {
                    a.expect(await conn.sftp.realpath(".")).toBe("/");
                    a.expect(await conn.sftp.realpath("/../../..")).toBe("/");
                    a.expect(await conn.sftp.realpath("/hello.txt")).toBe("/hello.txt");
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("symlink", (t) => {
        t.it("creates a symlink and readlink returns its stored target", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect();
                try {
                    await conn.sftp.symlink("/hello.txt", "/alias.txt");
                    a.expect(await conn.sftp.readlink("/alias.txt")).toBe("/hello.txt");
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("readlink", (t) => {
        t.it("reads symlink target and rejects on non-symlinks", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect();
                try {
                    await conn.sftp.symlink("hello.txt", "/rel.link");
                    a.expect(await conn.sftp.readlink("/rel.link")).toBe("hello.txt");
                    await a.rejects(() => conn.sftp.readlink("/hello.txt"), /SFTP:/);
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("mkdir", (t) => {
        t.it("creates directories with optional attrs and rmdir removes them", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect();
                try {
                    await conn.sftp.mkdir("/sub", { mode: 0o750 });
                    const st = await conn.sftp.stat("/sub");
                    a.expect(st.isDirectory).toBe(true);
                    a.expect(st.mode & 0o777).toBe(0o750);
                    await conn.sftp.rmdir("/sub");
                    await a.rejects(() => conn.sftp.stat("/sub"), /SFTP:/);
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("rmdir", (t) => {
        t.it("removes an empty directory and rejects on a non-empty directory", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect();
                try {
                    await conn.sftp.mkdir("/dir1");
                    await conn.sftp.writeFile("/dir1/a.txt", "x");
                    await a.rejects(() => conn.sftp.rmdir("/dir1"), /SFTP:/);
                    await conn.sftp.remove("/dir1/a.txt");
                    await conn.sftp.rmdir("/dir1");
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("remove", (t) => {
        t.it("removes files and rejects with NO_SUCH_FILE when missing", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect();
                try {
                    await conn.sftp.writeFile("/del.txt", "bye");
                    await conn.sftp.remove("/del.txt");
                    let err = null;
                    try {
                        await conn.sftp.remove("/del.txt");
                    } catch (e) {
                        err = e;
                    }
                    a.expect(err).not.toBeNull();
                    a.expect(err.code).toBe("NO_SUCH_FILE");
                    a.expect(err.status).toBe(2);
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("rename", (t) => {
        t.it("renames files and refuses overwriting an existing destination per v3", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect();
                try {
                    await conn.sftp.writeFile("/src.txt", "alpha");
                    await conn.sftp.rename("/src.txt", "/dst.txt");
                    a.expect(dec.decode(await conn.sftp.readFile("/dst.txt"))).toBe("alpha");
                    await conn.sftp.writeFile("/other.txt", "beta");
                    await a.rejects(() => conn.sftp.rename("/other.txt", "/dst.txt"), /SFTP:/);
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("readdir", (t) => {
        t.it("lists all entries with filename, longname, and attrs", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect();
                try {
                    await conn.sftp.writeFile("/item1.txt", "one");
                    const entries = await conn.sftp.readdir("/");
                    const names = entries.map((e) => e.filename);
                    a.expect(names).toContain("hello.txt");
                    a.expect(names).toContain("item1.txt");
                    const item = entries.find((e) => e.filename === "item1.txt");
                    a.expect(typeof item.longname).toBe("string");
                    a.expect(item.longname).toContain("item1.txt");
                    a.expect(item.attrs.isFile).toBe(true);
                    a.expect(item.attrs.size).toBe(3);
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("opendir", (t) => {
        t.it("streams directory batches through SFTPDir.read() and closes cleanly", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect();
                try {
                    const dir = await conn.sftp.opendir("/");
                    const all = [];
                    try {
                        for (;;) {
                            const batch = await dir.read();
                            if (batch === null) break;
                            for (const e of batch) all.push(e.filename);
                        }
                    } finally {
                        await dir.close();
                    }
                    a.expect(all).toContain("hello.txt");
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("open (file handle)", (t) => {
        t.it("supports open flags, streaming read/write, pread/pwrite, fstat, fsetstat, writePosition, and double-close rejection", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect({ dyna: { chunkBytes: 2048, maxInflight: 8 } });
                try {
                    // wx creates a new file and fails if it already exists
                    const f1 = await conn.sftp.open("/stream.bin", "wx", { mode: 0o600 });
                    try {
                        await f1.write("first-");
                        a.expect(f1.writePosition).toBe(6);
                        await f1.write(enc.encode("second"));
                        a.expect(f1.writePosition).toBe(12);
                        const st = await f1.stat();
                        a.expect(st.isFile).toBe(true);
                        await f1.setstat({ mode: 0o644 });
                    } finally {
                        await f1.close();
                    }
                    await a.rejects(() => f1.close(), /SFTP:/);
                    await a.rejects(() => conn.sftp.open("/stream.bin", "wx"), /SFTP:/);

                    // r+ with pread and pwrite
                    const f2 = await conn.sftp.open("/stream.bin", "r+");
                    try {
                        await f2.pwrite(6, "SECOND");
                        const slice = await f2.pread(0, 12);
                        a.expect(dec.decode(slice)).toBe("first-SECOND");
                        const chunks = [];
                        for (;;) {
                            const ch = await f2.read();
                            if (ch === null) break;
                            chunks.push(ch);
                        }
                        a.expect(dec.decode(concatBytes(...chunks))).toBe("first-SECOND");
                    } finally {
                        await f2.close();
                    }

                    // Append mode "a"
                    const f3 = await conn.sftp.open("/stream.bin", "a");
                    try {
                        await f3.write("!");
                    } finally {
                        await f3.close();
                    }
                    a.expect(dec.decode(await conn.sftp.readFile("/stream.bin"))).toBe("first-SECOND!");
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("readFile", (t) => {
        t.it("reads multi-chunk binary payloads across server maxReadBytes caps", async (a) => {
            const host = startSftpHost({ dyna: { maxReadBytes: 4096 } });
            try {
                const conn = await host.connect({ dyna: { chunkBytes: 8192, maxInflight: 8 } });
                try {
                    const payload = makePattern(25000, 19);
                    await conn.sftp.writeFile("/blob.bin", payload);
                    const got = await conn.sftp.readFile("/blob.bin");
                    a.expect(got).toEqual(payload);
                    a.expect(conn.sftp.stats.bytesRead).toBeGreaterThanOrEqual(payload.byteLength);
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("writeFile", (t) => {
        t.it("writes string and binary data with optional attrs and updates stats", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect();
                try {
                    await conn.sftp.writeFile("/note.txt", "hello world", { mode: 0o600 });
                    const st = await conn.sftp.stat("/note.txt");
                    a.expect(st.size).toBe(11);
                    a.expect(st.mode & 0o777).toBe(0o600);
                    a.expect(conn.sftp.stats.bytesWritten).toBeGreaterThanOrEqual(11);
                } finally {
                    await conn.close();
                }
            } finally {
                host.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("closes the SFTP session and rejects subsequent operations with NO_CONNECTION", async (a) => {
            const host = startSftpHost({});
            try {
                const conn = await host.connect();
                try {
                    await conn.sftp.close();
                    let err = null;
                    try {
                        await conn.sftp.stat("/hello.txt");
                    } catch (e) {
                        err = e;
                    }
                    a.expect(err).not.toBeNull();
                    a.expect(err.code).toBe("NO_CONNECTION");
                } finally {
                    conn.ssh.close();
                }
            } finally {
                host.close();
            }
        });
    });
});

// ============================================================================
// SFTPServer
// ============================================================================

m.cls("SFTPServer", (c) => {
    c.fn("serve", (t) => {
        t.it("enforces chroot, readOnly, async allow hook, maxHandles cap, and returns SFTPServeResult", async (a) => {
            // 1. readOnly + chroot symlink escape blocked
            const roHost = startSftpHost({ readOnly: true });
            try {
                const conn = await roHost.connect();
                try {
                    a.expect(dec.decode(await conn.sftp.readFile("/hello.txt"))).toBe("hello sftp\n");
                    let err = null;
                    try {
                        await conn.sftp.writeFile("/ro.txt", "nope");
                    } catch (e) {
                        err = e;
                    }
                    a.expect(err).not.toBeNull();
                    a.expect(err.code).toBe("PERMISSION_DENIED");
                    await a.rejects(() => conn.sftp.remove("/hello.txt"), /SFTP:/);
                    await a.rejects(() => conn.sftp.mkdir("/rodir"), /SFTP:/);
                } finally {
                    await conn.close();
                }
            } finally {
                roHost.close();
            }

            // 2. allow hook (async) + maxHandles cap + chroot symlink escape test
            const seenOps = [];
            const hookHost = startSftpHost({
                dyna: { maxHandles: 2, maxReadBytes: 4096 },
                allow: async (req) => {
                    seenOps.push(req);
                    if (req.path === "/forbidden.txt") return false;
                    return true;
                },
            });
            try {
                const conn = await hookHost.connect();
                try {
                    // Symlink pointing outside root is resolved relative to chroot root, never escapes
                    await conn.sftp.symlink("/../outside/secret.txt", "/escape.link");
                    await a.rejects(() => conn.sftp.readFile("/escape.link"), /SFTP:/);

                    // allow hook denies /forbidden.txt
                    let denyErr = null;
                    try {
                        await conn.sftp.writeFile("/forbidden.txt", "blocked");
                    } catch (e) {
                        denyErr = e;
                    }
                    a.expect(denyErr).not.toBeNull();
                    a.expect(denyErr.code).toBe("PERMISSION_DENIED");

                    // maxHandles = 2: third concurrent handle fails with FAILURE
                    const h1 = await conn.sftp.open("/hello.txt", "r");
                    const h2 = await conn.sftp.open("/hello.txt", "r");
                    try {
                        let capErr = null;
                        try {
                            await conn.sftp.open("/hello.txt", "r");
                        } catch (e) {
                            capErr = e;
                        }
                        a.expect(capErr).not.toBeNull();
                        a.expect(capErr.code).toBe("FAILURE");
                    } finally {
                        await h1.close();
                        await h2.close();
                    }

                    a.expect(seenOps.some((r) => r.op === "open" && r.path === "/forbidden.txt" && r.write === true && r.user === "alice")).toBe(true);
                } finally {
                    await conn.close();
                }
                // Wait briefly for server serve() promise to settle after client close
                for (let w = 0; w < 50 && hookHost.served.length === 0; w++) {
                    await new Promise((r) => setTimeout(r, 10));
                }
                a.expect(hookHost.served.length).toBeGreaterThanOrEqual(1);
                const sr = hookHost.served[0];
                a.expect(sr.requests).toBeGreaterThanOrEqual(1);
                a.expect(sr.denied).toBeGreaterThanOrEqual(1);
                a.expect(sr.error).toBeNull();
            } finally {
                hookHost.close();
            }

            // 3. Invalid arguments to SFTPServer.serve throw synchronously
            verify.rejectsAll(a, (bad) => SFTPServer.serve(bad, { root: tmpRoot }), [
                null,
                undefined,
                42,
                {},
            ], TypeError);
            verify.hostileArgs(a, (x) => SFTPServer.serve(x, { root: tmpRoot }));
        });
    });
});

m.run();

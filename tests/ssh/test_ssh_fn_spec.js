// covers: contract dyna:ssh.* -- function-level spec for SSHClient, SSHServer, SSHAgent, exec, forwarding
import { describeModule, verify } from "dyna:test";
import { SSHClient, SSHServer, SSHAgent } from "dyna:ssh";
import { ed25519Generate, ed25519Sign } from "dyna:crypto";
import { base64Encode } from "dyna:encoding";
import { sha256 } from "dyna:hash";
import { makeTempDir, makeDir, removeAll, writeFile, readFile } from "dyna:file";
import { pid, getEnv } from "dyna:sys";
import { TCPServer } from "dyna:net";
import { sockDir, sockDirsRemove } from "./agent_util.js";

const m = describeModule("dyna:ssh");
const enc = new TextEncoder();
const dec = new TextDecoder();

let tmpRoot = "";
let sockBase = "";
let ownSockDir = "";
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
    u64(v) {
        const b = new Uint8Array(8);
        new DataView(b.buffer).setBigUint64(0, BigInt(v), false);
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
        .u32(0x13572468)
        .u32(0x13572468)
        .str("ssh-ed25519")
        .str(kp.publicKey)
        .str(concatBytes(kp.privateKey, kp.publicKey))
        .str("dyna-spec")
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
    return { kp, privPem, pubBlob, pubLine };
}

function makeSkPubLine(kp, application = "ssh:") {
    const blob = new WireBuf()
        .str("sk-ssh-ed25519@openssh.com")
        .str(kp.publicKey)
        .str(application)
        .done();
    return "sk-ssh-ed25519@openssh.com " + base64Encode(blob);
}

function makeOpenSSHCert(subjectKey, caKey, opts = {}) {
    const now = Math.floor(Date.now() / 1000);
    const certType = opts.type === "host" ? 2 : 1;
    const nonce = new Uint8Array(32);
    for (let i = 0; i < 32; i++) nonce[i] = (i * 17 + 3) & 0xff;
    const principalsBuf = new WireBuf();
    for (const p of opts.principals || []) principalsBuf.str(p);
    const critBuf = new WireBuf();
    for (const [k, v] of opts.criticalOptions || []) {
        const valWire = new WireBuf().str(v).done();
        critBuf.str(k).str(valWire);
    }
    const extBuf = new WireBuf();
    const exts = opts.extensions || (certType === 1 ? ["permit-pty", "permit-port-forwarding"] : []);
    for (const e of exts) extBuf.str(e).str("");
    const tbs = new WireBuf()
        .str("ssh-ed25519-cert-v01@openssh.com")
        .str(nonce)
        .str(subjectKey.kp.publicKey)
        .u64(opts.serial ?? 7)
        .u32(certType)
        .str(opts.keyId ?? "spec-cert")
        .str(principalsBuf.done())
        .u64(opts.validAfter ?? (now - 300))
        .u64(opts.validBefore ?? (now + 3600))
        .str(critBuf.done())
        .str(extBuf.done())
        .str("")
        .str(caKey.pubBlob)
        .done();
    const sig = ed25519Sign(caKey.kp.privateKey, tbs);
    const sigBlob = new WireBuf().str("ssh-ed25519").str(sig).done();
    const certBlob = new WireBuf().raw(tbs).str(sigBlob).done();
    return "ssh-ed25519-cert-v01@openssh.com " + base64Encode(certBlob);
}

async function readStreamAll(rs) {
    const reader = rs.getReader();
    const parts = [];
    for (;;) {
        const { value, done } = await reader.read();
        if (done) break;
        parts.push(value);
    }
    return concatBytes(...parts);
}

function writeKnownHosts(port, pubLine, prefix = "") {
    const path = tmpRoot + "/kh_" + (++seq) + ".txt";
    const line = prefix ? `${prefix} [127.0.0.1]:${port} ${pubLine}\n` : `[127.0.0.1]:${port} ${pubLine}\n`;
    writeFile(path, line);
    return path;
}

function startEchoTcpServer() {
    const srv = new TCPServer({ port: 0 });
    srv.start({
        data(conn, chunk) {
            conn.write(chunk);
        },
        close() {},
        error() {},
    });
    return srv;
}

function tcpRoundTrip(port, payload) {
    return new Promise((resolve, reject) => {
        const chunks = [];
        let got = 0;
        let settled = false;
        const finish = (err, val) => {
            if (settled) return;
            settled = true;
            if (err) reject(err);
            else resolve(val);
        };
        const conn = TCPServer.connect(
            { host: "127.0.0.1", port },
            {
                connect(c) {
                    if (!c) {
                        finish(new Error("connect failed"));
                        return;
                    }
                    c.write(payload);
                },
                data(c, chunk) {
                    chunks.push(chunk.slice());
                    got += chunk.byteLength;
                    if (got >= payload.byteLength) {
                        c.close();
                        finish(null, concatBytes(...chunks));
                    }
                },
                close() {
                    if (!settled) finish(null, concatBytes(...chunks));
                },
                error(c, err) {
                    finish(err instanceof Error ? err : new Error(String(err)));
                },
            },
        );
        if (!conn) finish(new Error("connect returned null"));
    });
}

let hostKey;
let userKey;
let otherKey;
let caKey;

m.beforeAll(() => {
    tmpRoot = String(makeTempDir("dyna_ssh_spec_"));
    if (tmpRoot.length <= 72) {
        sockBase = tmpRoot;
    } else if (getEnv("DYNA_TEST_SOCK_ROOT")) {
        sockBase = sockDir(tmpRoot);
    } else {
        ownSockDir = ".agent-work/sa_" + pid() + "_" + Math.floor(Math.random() * 1e6).toString(36);
        makeDir(ownSockDir, { recursive: true, mode: 0o700 });
        sockBase = ownSockDir;
    }
    hostKey = makeEd25519KeyPair();
    userKey = makeEd25519KeyPair();
    otherKey = makeEd25519KeyPair();
    caKey = makeEd25519KeyPair();
});

m.afterAll(() => {
    sockDirsRemove();
    if (ownSockDir) {
        try {
            removeAll(ownSockDir);
        } catch {}
    }
    if (tmpRoot) {
        try {
            removeAll(tmpRoot);
        } catch {}
    }
});

// ============================================================================
// SSHClient
// ============================================================================

m.cls("SSHClient", (c) => {
    c.fn("constructor", (t) => {
        t.it("is private and throws TypeError on direct construction", (a) => {
            a.expect(() => new SSHClient()).toThrow(TypeError);
            a.expect(() => SSHClient()).toThrow(TypeError);
        });
    });

    c.fn("connect", (t) => {
        t.it("takes privateKey as string | BufferSource: a shared or non-buffer key is refused before any connection", async (a) => {
            const argRefused = async (v) => { try { await SSHClient.connect({ host: "127.0.0.1", port: 1, username: "u", privateKey: v }); return false; } catch (e) { return e instanceof TypeError && /typed array, DataView or ArrayBuffer/.test(e.message); } };
            a.expect(await argRefused(new SharedArrayBuffer(4))).toBe(true);
            a.expect(await argRefused(new Uint8Array(new SharedArrayBuffer(4)))).toBe(true);
            a.expect(await argRefused(5)).toBe(true);
            const det = new ArrayBuffer(4);
            det.transfer();
            a.expect(await argRefused(det)).toBe(false);
            for (const ok of [new Uint8Array(2), new Int16Array(2), new DataView(new ArrayBuffer(2)), new ArrayBuffer(2)]) a.expect(await argRefused(ok)).toBe(false);
        });

        t.it("connects with privateKey, inspects properties, banner, and dyna meta options", async (a) => {
            const srv = SSHServer.listen({
                hostKey: hostKey.privPem,
                authorizedKeys: userKey.pubLine + "\n",
                banner: "Welcome to dyna ssh spec\n",
                onSession: async (sess) => {
                    await sess.write("ok:" + sess.user);
                    sess.exit(0);
                },
            });
            try {
                const kh = writeKnownHosts(srv.port, hostKey.pubLine);
                const cli = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: srv.port,
                    username: "alice",
                    privateKey: enc.encode(userKey.privPem),
                    knownHosts: kh,
                    dyna: {
                        hostKeyPolicy: "strict",
                        allowRsaSha2_512: false,
                        maxPacketBytes: 65536,
                        windowBytes: 131072,
                        maxChannels: 8,
                        handshakeTimeoutMs: 15000,
                        rekeyBytes: 1048576,
                        rekeySeconds: 600,
                        shrinkBuffers: true,
                    },
                });
                try {
                    a.expect(cli).toBeInstanceOf(SSHClient);
                    a.expect(cli.connected).toBe(true);
                    a.expect(cli.closed).toBe(false);
                    a.expect(cli.banner).toBe("Welcome to dyna ssh spec\n");
                    a.expect(cli.serverVersion).toMatch(/^SSH-2\.0-/);
                    a.expect(cli.hostKey.type).toBe("ssh-ed25519");
                    a.expect(cli.hostKey.fingerprint).toStartWith("SHA256:");
                    a.expect(cli.algorithms.strictKex).toBe(true);
                    a.expect(cli.algorithms.hostKey).toBe("ssh-ed25519");
                    a.expect(Array.isArray(cli.serverSignatureAlgorithms)).toBe(true);
                    a.expect(cli.serverSignatureAlgorithms).toContain("ssh-ed25519");
                    const st = cli.stats;
                    a.expect(st.bytesIn).toBeGreaterThan(0);
                    a.expect(st.bytesOut).toBeGreaterThan(0);
                    a.expect(st.packetsIn).toBeGreaterThan(0);
                    a.expect(st.packetsOut).toBeGreaterThan(0);
                    a.expect(st.rekeys).toBe(0);
                    a.expect(st.openChannels).toBe(0);
                    a.expect(typeof st.bufferBytes).toBe("number");
                } finally {
                    cli.close();
                }
            } finally {
                srv.close();
            }
        });

        t.it("enforces knownHosts strict, accept-new, revoked, and @cert-authority host certs", async (a) => {
            const hostCert = makeOpenSSHCert(hostKey, caKey, {
                type: "host",
                principals: ["127.0.0.1"],
                keyId: "host-cert-1",
            });
            const srv = SSHServer.listen({
                hostKey: hostKey.privPem,
                hostCertificate: hostCert,
                authorizedKeys: userKey.pubLine + "\n",
                onSession: (s) => {
                    s.exit(0);
                },
            });
            try {
                const missingKh = tmpRoot + "/kh_missing_" + (++seq);
                await a.rejects(
                    () => SSHClient.connect({
                        host: "127.0.0.1",
                        port: srv.port,
                        username: "alice",
                        privateKey: userKey.privPem,
                        knownHosts: missingKh,
                    }),
                    /SSH:/,
                );

                // accept-new writes a hashed known_hosts entry and trusts it on reconnect
                const acceptKh = tmpRoot + "/kh_accept_" + (++seq);
                const c1 = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: srv.port,
                    username: "alice",
                    privateKey: userKey.privPem,
                    knownHosts: acceptKh,
                    dyna: { hostKeyPolicy: "accept-new" },
                });
                c1.close();
                const khText = readFile(acceptKh);
                a.expect(khText).toStartWith("|1|");

                const c2 = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: srv.port,
                    username: "alice",
                    privateKey: userKey.privPem,
                    knownHosts: acceptKh,
                    dyna: { hostKeyPolicy: "strict" },
                });
                c2.close();

                // @revoked refuses even under accept-new
                const revKh = writeKnownHosts(srv.port, hostKey.pubLine, "@revoked");
                await a.rejects(
                    () => SSHClient.connect({
                        host: "127.0.0.1",
                        port: srv.port,
                        username: "alice",
                        privateKey: userKey.privPem,
                        knownHosts: revKh,
                        dyna: { hostKeyPolicy: "accept-new" },
                    }),
                    /SSH:/,
                );

                // @cert-authority trusts the host certificate
                const caKh = writeKnownHosts(srv.port, caKey.pubLine, "@cert-authority");
                const c3 = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: srv.port,
                    username: "alice",
                    privateKey: userKey.privPem,
                    knownHosts: caKh,
                });
                try {
                    a.expect(c3.hostKey.type).toBe("ssh-ed25519-cert-v01@openssh.com");
                    a.expect(c3.algorithms.hostKey).toBe("ssh-ed25519-cert-v01@openssh.com");
                } finally {
                    c3.close();
                }
            } finally {
                srv.close();
            }
        });

        t.it("authenticates with user certificate, securityKey, and ProxyJump via", async (a) => {
            const userCert = makeOpenSSHCert(userKey, caKey, {
                type: "user",
                principals: ["alice"],
                keyId: "alice-user-cert",
                serial: 99,
            });
            const skKp = ed25519Generate();
            const skApp = "ssh:spec.local";
            const skLine = makeSkPubLine(skKp, skApp);

            let seenSession = null;
            const targetSrv = SSHServer.listen({
                hostKey: hostKey.privPem,
                authorizedKeys: skLine + "\n",
                trustedUserCAKeys: caKey.pubLine + "\n",
                onSession: async (sess) => {
                    seenSession = {
                        user: sess.user,
                        keyType: sess.keyType,
                        cert: sess.certificate,
                    };
                    await sess.write(sess.keyType);
                    sess.exit(0);
                },
            });
            const jumpSrv = SSHServer.listen({
                hostKey: otherKey.privPem,
                authorizedKeys: userKey.pubLine + "\n",
                forward: (req) => req.type === "local" && req.port === targetSrv.port,
                onSession: (s) => {
                    s.exit(0);
                },
            });
            try {
                const targetKh = writeKnownHosts(targetSrv.port, hostKey.pubLine);
                const jumpKh = writeKnownHosts(jumpSrv.port, otherKey.pubLine);

                // User certificate login
                const certCli = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: targetSrv.port,
                    username: "alice",
                    privateKey: userKey.privPem,
                    certificate: userCert,
                    knownHosts: targetKh,
                });
                try {
                    const ex = await certCli.exec("check");
                    const out = dec.decode(await readStreamAll(ex.stdout));
                    const status = await ex.exit;
                    a.expect(status.exitCode).toBe(0);
                    a.expect(out).toBe("ssh-ed25519-cert-v01@openssh.com");
                    a.expect(seenSession.cert.type).toBe("user");
                    a.expect(seenSession.cert.keyId).toBe("alice-user-cert");
                    a.expect(seenSession.cert.serial).toBe(99);
                    a.expect(seenSession.cert.principals).toContain("alice");
                } finally {
                    certCli.close();
                }

                // securityKey login with sync signer
                const skCli = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: targetSrv.port,
                    username: "bob",
                    knownHosts: targetKh,
                    securityKey: {
                        publicKey: skKp.publicKey,
                        application: skApp,
                        sign: ({ application, clientDataHash }) => {
                            const flags = 0x01;
                            const counter = 7;
                            const msg = new WireBuf()
                                .raw(sha256(enc.encode(application)))
                                .u8(flags)
                                .u32(counter)
                                .raw(clientDataHash)
                                .done();
                            return { signature: ed25519Sign(skKp.privateKey, msg), flags, counter };
                        },
                    },
                });
                try {
                    const ex = await skCli.exec("sk");
                    const out = dec.decode(await readStreamAll(ex.stdout));
                    await ex.exit;
                    a.expect(out).toBe("sk-ssh-ed25519@openssh.com");
                } finally {
                    skCli.close();
                }

                // ProxyJump via jumpSrv to targetSrv
                const jumpCli = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: jumpSrv.port,
                    username: "jump",
                    privateKey: userKey.privPem,
                    knownHosts: jumpKh,
                });
                try {
                    const innerCli = await SSHClient.connect({
                        host: "127.0.0.1",
                        port: targetSrv.port,
                        username: "alice",
                        privateKey: userKey.privPem,
                        certificate: userCert,
                        knownHosts: targetKh,
                        via: jumpCli,
                    });
                    try {
                        a.expect(innerCli.connected).toBe(true);
                        const ex = await innerCli.exec("via-test");
                        const out = dec.decode(await readStreamAll(ex.stdout));
                        await ex.exit;
                        a.expect(out).toBe("ssh-ed25519-cert-v01@openssh.com");
                    } finally {
                        innerCli.close();
                    }
                    a.expect(jumpCli.connected).toBe(true);
                } finally {
                    jumpCli.close();
                }
            } finally {
                jumpSrv.close();
                targetSrv.close();
            }
        });

        t.it("rejects invalid options, unknown keys, bad ranges, and hostile args", (a) => {
            const valid = {
                host: "127.0.0.1",
                port: 2222,
                username: "alice",
                privateKey: userKey.privPem,
            };
            verify.rejectsAll(a, (bad) => SSHClient.connect(bad), [
                null,
                undefined,
                42,
                "str",
                {},
                { ...valid, unknownOpt: 1 },
                { ...valid, host: 123 },
                { ...valid, username: 123 },
                { ...valid, host: "bad\0host" },
                { ...valid, username: "bad\0user" },
                { host: "127.0.0.1", username: "a" },
                { host: "127.0.0.1", username: "a", passphrase: "pw" },
                { ...valid, privateKey: "not-a-key" },
                { ...valid, certificate: "bad-cert" },
                { ...valid, via: {} },
                { ...valid, dyna: { bogus: 1 } },
                { ...valid, dyna: { hostKeyPolicy: "loose" } },
            ], TypeError);

            verify.rejectsAll(a, (bad) => SSHClient.connect({ ...valid, ...bad }), [
                { port: 0 },
                { port: 65536 },
                { dyna: { maxPacketBytes: 100 } },
                { dyna: { windowBytes: 100 } },
                { dyna: { maxChannels: 0 } },
                { dyna: { handshakeTimeoutMs: 0 } },
                { dyna: { rekeyBytes: 100 } },
                { dyna: { rekeySeconds: 0 } },
            ], RangeError);

            verify.hostileArgs(a, (x) => SSHClient.connect(x));
        });
    });

    c.fn("exec", (t) => {
        t.it("streams stdin/stdout/stderr, exit code, exit signal, signal(), and close()", async (a) => {
            const srv = SSHServer.listen({
                hostKey: hostKey.privPem,
                authorizedKeys: userKey.pubLine + "\n",
                onSession: async (sess) => {
                    if (sess.command === "echo-stdin") {
                        const data = await readStreamAll(sess.stdin);
                        await sess.write(data);
                        await sess.writeStderr("stderr-line\n");
                        sess.exit(7);
                        return;
                    }
                    if (sess.command === "wait-sig") {
                        sess.onsignal = (name) => {
                            sess.write("sig:" + name).then(() => sess.exit(0));
                        };
                        await sess.write("ready");
                        return new Promise(() => {});
                    }
                    if (sess.command === "kill-me") {
                        sess.kill("SIGUSR2", "terminated");
                        return;
                    }
                    if (sess.command === "hang") {
                        return new Promise(() => {});
                    }
                    sess.exit(0);
                },
            });
            try {
                const cli = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: srv.port,
                    username: "alice",
                    privateKey: userKey.privPem,
                    knownHosts: writeKnownHosts(srv.port, hostKey.pubLine),
                    dyna: { maxChannels: 2 },
                });
                try {
                    const ex = await cli.exec("echo-stdin");
                    await ex.write("hello ");
                    await ex.write(enc.encode("world"));
                    ex.end();
                    const [out, err, status] = await Promise.all([
                        readStreamAll(ex.stdout),
                        readStreamAll(ex.stderr),
                        ex.exit,
                    ]);
                    a.expect(dec.decode(out)).toBe("hello world");
                    a.expect(dec.decode(err)).toBe("stderr-line\n");
                    a.expect(status.exitCode).toBe(7);
                    a.expect(status.signal).toBeNull();
                    a.expect(status.coreDumped).toBe(false);
                    a.expect(status.error).toBeNull();

                    // signal() sends signal to server session.onsignal
                    const sigEx = await cli.exec("wait-sig");
                    const rdr = sigEx.stdout.getReader();
                    const first = await rdr.read();
                    a.expect(dec.decode(first.value)).toBe("ready");
                    a.expect(() => sigEx.signal("bad-sig!")).toThrow(TypeError);
                    sigEx.signal("SIGTERM");
                    const second = await rdr.read();
                    a.expect(dec.decode(second.value)).toBe("sig:TERM");
                    rdr.releaseLock();
                    const sigStatus = await sigEx.exit;
                    a.expect(sigStatus.exitCode).toBe(0);

                    // kill() produces exit-signal status
                    const killEx = await cli.exec("kill-me");
                    const killStatus = await killEx.exit;
                    a.expect(killStatus.exitCode).toBeNull();
                    a.expect(killStatus.signal).toBe("USR2");
                    a.expect(killStatus.message).toBe("terminated");

                    // close() terminates a hanging channel
                    const hangEx = await cli.exec("hang");
                    hangEx.close();
                    const hangStatus = await hangEx.exit;
                    a.expect(hangStatus.exitCode).toBeNull();
                } finally {
                    cli.close();
                }
            } finally {
                srv.close();
            }
        });
    });

    c.fn("rekey", (t) => {
        t.it("triggers client-initiated rekey and keeps exec operational", async (a) => {
            const srv = SSHServer.listen({
                hostKey: hostKey.privPem,
                authorizedKeys: userKey.pubLine + "\n",
                onSession: async (sess) => {
                    await sess.write("after-rekey");
                    sess.exit(0);
                },
            });
            try {
                const cli = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: srv.port,
                    username: "alice",
                    privateKey: userKey.privPem,
                    knownHosts: writeKnownHosts(srv.port, hostKey.pubLine),
                });
                try {
                    cli.rekey();
                    const ex = await cli.exec("ping");
                    const out = dec.decode(await readStreamAll(ex.stdout));
                    await ex.exit;
                    a.expect(out).toBe("after-rekey");
                    a.expect(cli.stats.rekeys).toBeGreaterThanOrEqual(1);
                } finally {
                    cli.close();
                }
            } finally {
                srv.close();
            }
        });
    });

    c.fn("forwardLocal", (t) => {
        t.it("relays TCP traffic through direct-tcpip and validates options", async (a) => {
            const echoSrv = startEchoTcpServer();
            const seenForwards = [];
            const sshSrv = SSHServer.listen({
                hostKey: hostKey.privPem,
                authorizedKeys: userKey.pubLine + "\n",
                forward: (req) => {
                    seenForwards.push(req);
                    return req.type === "local" && req.port === echoSrv.port;
                },
                onSession: (s) => {
                    s.exit(0);
                },
            });
            try {
                const cli = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: sshSrv.port,
                    username: "alice",
                    privateKey: userKey.privPem,
                    knownHosts: writeKnownHosts(sshSrv.port, hostKey.pubLine),
                });
                try {
                    a.expect(() => cli.forwardLocal({ host: "127.0.0.1", port: echoSrv.port, remoteHost: "127.0.0.1" })).toThrow(TypeError);
                    a.expect(() => cli.forwardLocal({ host: "127.0.0.1", port: 0 })).toThrow(RangeError);
                    a.expect(() => cli.forwardLocal({ host: "127.0.0.1", port: 70000 })).toThrow(RangeError);

                    const fwd = cli.forwardLocal({
                        host: "127.0.0.1",
                        port: echoSrv.port,
                        localHost: "127.0.0.1",
                        localPort: 0,
                    });
                    try {
                        a.expect(fwd.type).toBe("local");
                        a.expect(fwd.listenHost).toBe("127.0.0.1");
                        a.expect(fwd.listenPort).toBeGreaterThan(0);
                        a.expect(fwd.targetHost).toBe("127.0.0.1");
                        a.expect(fwd.targetPort).toBe(echoSrv.port);
                        a.expect(fwd.closed).toBe(false);

                        const payload = enc.encode("local-forward-payload");
                        const echoed = await tcpRoundTrip(fwd.listenPort, payload);
                        a.expect(dec.decode(echoed)).toBe("local-forward-payload");
                        a.expect(fwd.connections).toBeGreaterThanOrEqual(1);
                        a.expect(seenForwards.length).toBeGreaterThanOrEqual(1);
                        a.expect(seenForwards[0].type).toBe("local");
                        a.expect(seenForwards[0].username).toBe("alice");
                    } finally {
                        fwd.close();
                        fwd.close();
                        a.expect(fwd.closed).toBe(true);
                    }
                } finally {
                    cli.close();
                }
            } finally {
                sshSrv.close();
                echoSrv.close();
            }
        });
    });

    c.fn("forwardRemote", (t) => {
        t.it("relays TCP traffic through tcpip-forward and validates options", async (a) => {
            const echoSrv = startEchoTcpServer();
            const sshSrv = SSHServer.listen({
                hostKey: hostKey.privPem,
                authorizedKeys: userKey.pubLine + "\n",
                forward: async (req) => req.type === "remote",
                onSession: (s) => {
                    s.exit(0);
                },
            });
            try {
                const cli = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: sshSrv.port,
                    username: "alice",
                    privateKey: userKey.privPem,
                    knownHosts: writeKnownHosts(sshSrv.port, hostKey.pubLine),
                });
                try {
                    a.expect(() => cli.forwardRemote({ host: "127.0.0.1", port: echoSrv.port, localPort: 0 })).toThrow(TypeError);
                    a.expect(() => cli.forwardRemote({ host: "127.0.0.1", port: 0 })).toThrow(RangeError);

                    const fwd = await cli.forwardRemote({
                        host: "127.0.0.1",
                        port: echoSrv.port,
                        remoteHost: "127.0.0.1",
                        remotePort: 0,
                    });
                    try {
                        a.expect(fwd.type).toBe("remote");
                        a.expect(fwd.listenHost).toBe("127.0.0.1");
                        a.expect(fwd.listenPort).toBeGreaterThan(0);
                        a.expect(fwd.targetHost).toBe("127.0.0.1");
                        a.expect(fwd.targetPort).toBe(echoSrv.port);
                        a.expect(fwd.closed).toBe(false);

                        const payload = enc.encode("remote-forward-payload");
                        const echoed = await tcpRoundTrip(fwd.listenPort, payload);
                        a.expect(dec.decode(echoed)).toBe("remote-forward-payload");
                        a.expect(fwd.connections).toBeGreaterThanOrEqual(1);
                    } finally {
                        fwd.close();
                        fwd.close();
                        a.expect(fwd.closed).toBe(true);
                    }
                } finally {
                    cli.close();
                }
            } finally {
                sshSrv.close();
                echoSrv.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, prototypeIntegrity, and close-in-getter guard", async (a) => {
            const srv = SSHServer.listen({
                hostKey: hostKey.privPem,
                authorizedKeys: userKey.pubLine + "\n",
                onSession: (s) => {
                    s.exit(0);
                },
            });
            try {
                const kh = writeKnownHosts(srv.port, hostKey.pubLine);
                const c1 = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: srv.port,
                    username: "alice",
                    privateKey: userKey.privPem,
                    knownHosts: kh,
                });
                try {
                    verify.prototypeIntegrity(a, () => {
                        void c1.stats;
                        void c1.algorithms;
                        void c1.hostKey;
                    });
                    a.expect(() => {
                        c1.forwardLocal({
                            get host() {
                                c1.close();
                                return "127.0.0.1";
                            },
                            port: 80,
                        });
                    }).toThrow(TypeError);
                    a.expect(c1.closed).toBe(false);
                } finally {
                    c1.close();
                    c1.close();
                }
                a.expect(c1.closed).toBe(true);
                a.expect(() => c1.connected).toThrow(TypeError);

                const c2 = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: srv.port,
                    username: "alice",
                    privateKey: userKey.privPem,
                    knownHosts: kh,
                });
                c2.dispose();
                a.expect(c2.closed).toBe(true);

                const c3 = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: srv.port,
                    username: "alice",
                    privateKey: userKey.privPem,
                    knownHosts: kh,
                });
                c3[Symbol.dispose]();
                a.expect(c3.closed).toBe(true);
            } finally {
                srv.close();
            }
        });
    });
});

// ============================================================================
// SSHServer
// ============================================================================

m.cls("SSHServer", (c) => {
    c.fn("constructor", (t) => {
        t.it("is private and throws TypeError on direct construction", (a) => {
            a.expect(() => new SSHServer()).toThrow(TypeError);
            a.expect(() => SSHServer()).toThrow(TypeError);
        });
    });

    c.fn("listen", (t) => {
        t.it("supports authorize hook (sync/async), session metadata, async rejection, and server dyna caps", async (a) => {
            const authReqs = [];
            let sessSnapshot = null;
            const srv = SSHServer.listen({
                host: "127.0.0.1",
                port: 0,
                hostKey: hostKey.privPem,
                authorizedKeys: userKey.pubLine + "\n",
                authorize: async (req) => {
                    authReqs.push(req);
                    return req.username === "alice";
                },
                onSession: async (sess) => {
                    sessSnapshot = {
                        user: sess.user,
                        type: sess.type,
                        command: sess.command,
                        requestedCommand: sess.requestedCommand,
                        env: sess.env,
                        pty: sess.pty,
                        remoteAddress: sess.remoteAddress,
                        keyType: sess.keyType,
                        keyFingerprint: sess.keyFingerprint,
                        certificate: sess.certificate,
                    };
                    if (sess.command === "throw-err") {
                        throw new Error("boom-session");
                    }
                    if (sess.command === "end-and-close") {
                        await sess.write("partial");
                        sess.end();
                        sess.exit(0);
                        return;
                    }
                    await sess.write("ok");
                },
                dyna: {
                    maxConnections: 8,
                    maxAuthTries: 3,
                    maxChannels: 4,
                    windowBytes: 131072,
                    maxPacketBytes: 65536,
                    handshakeTimeoutMs: 15000,
                    idleTimeoutMs: 0,
                    rekeyBytes: 1048576,
                    rekeySeconds: 600,
                    shrinkBuffers: true,
                    publicForwardBinds: false,
                },
            });
            try {
                a.expect(srv).toBeInstanceOf(SSHServer);
                a.expect(srv.host).toBe("127.0.0.1");
                a.expect(srv.port).toBeGreaterThan(0);
                a.expect(srv.closed).toBe(false);

                const kh = writeKnownHosts(srv.port, hostKey.pubLine);

                // Denied user rejected by authorize hook
                await a.rejects(
                    () => SSHClient.connect({
                        host: "127.0.0.1",
                        port: srv.port,
                        username: "mallory",
                        privateKey: userKey.privPem,
                        knownHosts: kh,
                    }),
                    /SSH:/,
                );

                // Allowed user succeeds
                const cli = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: srv.port,
                    username: "alice",
                    privateKey: userKey.privPem,
                    knownHosts: kh,
                });
                try {
                    const ex1 = await cli.exec("end-and-close");
                    const out1 = dec.decode(await readStreamAll(ex1.stdout));
                    const st1 = await ex1.exit;
                    a.expect(out1).toBe("partial");
                    a.expect(st1.exitCode).toBe(0);
                    a.expect(sessSnapshot.user).toBe("alice");
                    a.expect(sessSnapshot.type).toBe("exec");
                    a.expect(sessSnapshot.command).toBe("end-and-close");
                    a.expect(sessSnapshot.requestedCommand).toBe("end-and-close");
                    a.expect(sessSnapshot.remoteAddress).toBe("127.0.0.1");
                    a.expect(sessSnapshot.keyType).toBe("ssh-ed25519");
                    a.expect(sessSnapshot.keyFingerprint).toStartWith("SHA256:");
                    a.expect(sessSnapshot.certificate).toBeNull();

                    // Async onSession rejection writes reason to stderr and exits 1
                    const ex2 = await cli.exec("throw-err");
                    const err2 = dec.decode(await readStreamAll(ex2.stderr));
                    const st2 = await ex2.exit;
                    a.expect(st2.exitCode).toBe(1);
                    a.expect(err2).toContain("boom-session");

                    a.expect(authReqs.length).toBeGreaterThanOrEqual(2);
                    const aliceReq = authReqs.find((r) => r.username === "alice");
                    a.expect(aliceReq.listed).toBe(true);
                    a.expect(aliceReq.keyType).toBe("ssh-ed25519");
                    a.expect(aliceReq.fingerprint).toStartWith("SHA256:");
                    a.expect(aliceReq.publicKey).toBe(userKey.pubLine);
                    a.expect(aliceReq.remoteAddress).toBe("127.0.0.1");

                    const stats = srv.stats;
                    a.expect(stats.accepted).toBeGreaterThanOrEqual(2);
                    a.expect(typeof stats.refused).toBe("number");
                    a.expect(stats.connections).toBeGreaterThanOrEqual(1);
                    a.expect(stats.authenticated).toBeGreaterThanOrEqual(1);
                    a.expect(typeof stats.channels).toBe("number");
                } finally {
                    cli.close();
                }
            } finally {
                srv.close();
            }
        });

        t.it("rejects invalid server options, missing auth sources, bad dyna ranges, and hostile args", (a) => {
            const base = {
                hostKey: hostKey.privPem,
                authorizedKeys: userKey.pubLine + "\n",
                onSession: () => {},
            };
            verify.rejectsAll(a, (bad) => SSHServer.listen(bad), [
                null,
                undefined,
                42,
                {},
                { ...base, unknownKey: 1 },
                { ...base, host: 123 },
                { hostKey: hostKey.privPem, onSession: () => {} },
                { hostKey: "bad-key", authorizedKeys: userKey.pubLine, onSession: () => {} },
                { ...base, onSession: "not-a-fn" },
                { ...base, authorize: "not-a-fn" },
                { ...base, forward: "not-a-fn" },
                { ...base, authorizedKeys: "from=\"1.2.3.4\" " + userKey.pubLine },
                { ...base, dyna: { bogus: 1 } },
            ], TypeError);

            verify.rejectsAll(a, (bad) => SSHServer.listen({ ...base, ...bad }), [
                { port: -1 },
                { port: 65536 },
                { dyna: { maxConnections: 0 } },
                { dyna: { maxAuthTries: 0 } },
                { dyna: { maxChannels: 0 } },
                { dyna: { windowBytes: 100 } },
                { dyna: { maxPacketBytes: 100 } },
                { dyna: { handshakeTimeoutMs: 0 } },
                { dyna: { rekeyBytes: 100 } },
                { dyna: { rekeySeconds: 0 } },
            ], RangeError);

            verify.hostileArgs(a, (x) => SSHServer.listen(x));
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, and prototypeIntegrity", (a) => {
            const s1 = SSHServer.listen({
                hostKey: hostKey.privPem,
                authorizedKeys: userKey.pubLine + "\n",
                onSession: () => {},
            });
            try {
                verify.prototypeIntegrity(a, () => {
                    void s1.port;
                    void s1.host;
                    void s1.stats;
                });
            } finally {
                s1.close();
                s1.close();
            }
            a.expect(s1.closed).toBe(true);

            const s2 = SSHServer.listen({
                hostKey: hostKey.privPem,
                authorizedKeys: userKey.pubLine + "\n",
                onSession: () => {},
            });
            s2.dispose();
            a.expect(s2.closed).toBe(true);

            const s3 = SSHServer.listen({
                hostKey: hostKey.privPem,
                authorizedKeys: userKey.pubLine + "\n",
                onSession: () => {},
            });
            s3[Symbol.dispose]();
            a.expect(s3.closed).toBe(true);
        });
    });
});

// ============================================================================
// SSHAgent
// ============================================================================

m.cls("SSHAgent", (c) => {
    c.fn("constructor", (t) => {
        t.it("is private and throws TypeError on direct construction", (a) => {
            a.expect(() => new SSHAgent()).toThrow(TypeError);
            a.expect(() => SSHAgent()).toThrow(TypeError);
        });
    });

    c.fn("listen", (t) => {
        t.it("listens on a unix socket, authenticates SSHClient via agent, and tracks stats", async (a) => {
            const sockPath = sockBase + "/a" + (++seq) + ".s";
            const agent = SSHAgent.listen({
                path: sockPath,
                keys: [
                    {
                        privateKey: userKey.privPem,
                        comment: "alice-key",
                        lifetimeSeconds: 3600,
                    },
                ],
                dyna: { maxKeys: 4, maxConnections: 8 },
            });
            const srv = SSHServer.listen({
                hostKey: hostKey.privPem,
                authorizedKeys: userKey.pubLine + "\n",
                onSession: async (sess) => {
                    await sess.write("via-agent:" + sess.user);
                    sess.exit(0);
                },
            });
            try {
                a.expect(agent).toBeInstanceOf(SSHAgent);
                a.expect(agent.path).toBe(sockPath);
                a.expect(agent.locked).toBe(false);
                a.expect(agent.closed).toBe(false);
                const ids = agent.list();
                a.expect(ids.length).toBe(1);
                a.expect(ids[0].type).toBe("ssh-ed25519");
                a.expect(ids[0].publicKey).toBe(userKey.pubLine);
                a.expect(ids[0].fingerprint).toStartWith("SHA256:");
                a.expect(ids[0].comment).toBe("alice-key");
                a.expect(ids[0].expiresAt).toBeGreaterThan(Date.now());
                a.expect(ids[0].canSign).toBe(true);

                const cli = await SSHClient.connect({
                    host: "127.0.0.1",
                    port: srv.port,
                    username: "alice",
                    agent: sockPath,
                    knownHosts: writeKnownHosts(srv.port, hostKey.pubLine),
                });
                try {
                    const ex = await cli.exec("hi");
                    const out = dec.decode(await readStreamAll(ex.stdout));
                    await ex.exit;
                    a.expect(out).toBe("via-agent:alice");
                } finally {
                    cli.close();
                }

                const st = agent.stats;
                a.expect(st.keys).toBe(1);
                a.expect(st.accepted).toBeGreaterThanOrEqual(1);
                a.expect(st.requests).toBeGreaterThanOrEqual(2);
                a.expect(st.signatures).toBeGreaterThanOrEqual(1);
                a.expect(st.offloaded).toBeGreaterThanOrEqual(1);
                a.expect(typeof st.refused).toBe("number");
                a.expect(typeof st.refusedConnections).toBe("number");
            } finally {
                srv.close();
                agent.close();
            }
        });

        t.it("rejects invalid agent options, overlong path, bad dyna caps, and hostile args", (a) => {
            const p = sockBase + "/b" + (++seq) + ".s";
            verify.rejectsAll(a, (bad) => SSHAgent.listen(bad), [
                null,
                undefined,
                42,
                {},
                { path: "" },
                { path: "a".repeat(200) },
                { path: p, unknownKey: 1 },
                { path: p, keys: "not-array" },
                { path: p, dyna: { bogus: 1 } },
            ], TypeError);

            verify.rejectsAll(a, (bad) => SSHAgent.listen({ path: p, dyna: bad }), [
                { maxKeys: 0 },
                { maxKeys: 65537 },
                { maxConnections: 0 },
                { maxConnections: 4097 },
            ], RangeError);

            verify.hostileArgs(a, (x) => SSHAgent.listen(x));
        });
    });

    c.fn("add", (t) => {
        t.it("adds, replaces, supports user cert, enforces maxKeys, and validates args", (a) => {
            const sockPath = sockBase + "/d" + (++seq) + ".s";
            const agent = SSHAgent.listen({
                path: sockPath,
                dyna: { maxKeys: 2 },
            });
            try {
                const id1 = agent.add({ privateKey: userKey.privPem, comment: "k1" });
                a.expect(id1.publicKey).toBe(userKey.pubLine);
                a.expect(id1.comment).toBe("k1");
                a.expect(id1.expiresAt).toBeNull();
                a.expect(id1.canSign).toBe(true);

                // Replace same public key updates comment without growing count
                const id1b = agent.add({ privateKey: userKey.privPem, comment: "k1-updated" });
                a.expect(id1b.comment).toBe("k1-updated");
                a.expect(agent.list().length).toBe(1);

                // Add a user certificate identity
                const cert = makeOpenSSHCert(otherKey, caKey, {
                    type: "user",
                    principals: ["bob"],
                    keyId: "bob-cert",
                });
                const id2 = agent.add({ privateKey: otherKey.privPem, certificate: cert, comment: "cert" });
                a.expect(id2.type).toBe("ssh-ed25519-cert-v01@openssh.com");
                a.expect(agent.list().length).toBe(2);

                // Past maxKeys throws RangeError
                const thirdKey = makeEd25519KeyPair();
                a.expect(() => agent.add({ privateKey: thirdKey.privPem })).toThrow(RangeError);

                verify.rejectsAll(a, (bad) => agent.add(bad), [
                    null,
                    undefined,
                    {},
                    { privateKey: "bad" },
                    { privateKey: userKey.privPem, extra: 1 },
                ], TypeError);
            } finally {
                agent.close();
            }
        });
    });

    c.fn("remove", (t) => {
        t.it("removes an identity by publicKey line and returns boolean", (a) => {
            const sockPath = sockBase + "/r" + (++seq) + ".s";
            const agent = SSHAgent.listen({
                path: sockPath,
                keys: [{ privateKey: userKey.privPem }],
            });
            try {
                a.expect(agent.remove(otherKey.pubLine)).toBe(false);
                a.expect(agent.remove(userKey.pubLine)).toBe(true);
                a.expect(agent.remove(userKey.pubLine)).toBe(false);
                a.expect(agent.list().length).toBe(0);
                a.expect(() => agent.remove("not-a-pubkey")).toThrow(TypeError);
            } finally {
                agent.close();
            }
        });
    });

    c.fn("removeAll", (t) => {
        t.it("drops all identities from the agent", (a) => {
            const sockPath = sockBase + "/x" + (++seq) + ".s";
            const agent = SSHAgent.listen({
                path: sockPath,
                keys: [
                    { privateKey: userKey.privPem },
                    { privateKey: otherKey.privPem },
                ],
            });
            try {
                a.expect(agent.list().length).toBe(2);
                agent.removeAll();
                a.expect(agent.list().length).toBe(0);
                a.expect(agent.stats.keys).toBe(0);
            } finally {
                agent.close();
            }
        });
    });

    c.fn("list", (t) => {
        t.it("returns identities in add order", (a) => {
            const sockPath = sockBase + "/l" + (++seq) + ".s";
            const agent = SSHAgent.listen({ path: sockPath });
            try {
                a.expect(agent.list()).toEqual([]);
                agent.add({ privateKey: userKey.privPem, comment: "first" });
                agent.add({ privateKey: otherKey.privPem, comment: "second" });
                const ids = agent.list();
                a.expect(ids.map((x) => x.comment)).toEqual(["first", "second"]);
            } finally {
                agent.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, prototypeIntegrity, and close-in-getter guard", (a) => {
            const s1 = sockBase + "/c1_" + (++seq) + ".s";
            const a1 = SSHAgent.listen({ path: s1 });
            try {
                verify.prototypeIntegrity(a, () => {
                    a1.list();
                    void a1.stats;
                });
                a.expect(() => {
                    a1.add({
                        get privateKey() {
                            a1.close();
                            return userKey.privPem;
                        },
                    });
                }).toThrow(TypeError);
                a.expect(a1.closed).toBe(false);
            } finally {
                a1.close();
                a1.close();
            }
            a.expect(a1.closed).toBe(true);

            const s2 = sockBase + "/c2_" + (++seq) + ".s";
            const a2 = SSHAgent.listen({ path: s2 });
            a2.dispose();
            a.expect(a2.closed).toBe(true);

            const s3 = sockBase + "/c3_" + (++seq) + ".s";
            const a3 = SSHAgent.listen({ path: s3 });
            a3[Symbol.dispose]();
            a.expect(a3.closed).toBe(true);
        });
    });
});

m.run();

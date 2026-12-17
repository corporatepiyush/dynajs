// covers: integration dyna:ssh.SSHClient dyna:sftp.SFTPClient -- real OpenSSH Ed25519, exec streaming, SFTP full lifecycle, local port forwarding, and auth rejection
import { SSHClient } from "dyna:ssh";
import { SFTPClient } from "dyna:sftp";
import { TCPServer } from "dyna:net";
import { SHA256Hex } from "dyna:hash";
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 (or run docker/interop-test.sh) for live OpenSSH interop";

async function readStreamBytes(stream) {
    const chunks = [];
    let total = 0;
    for await (const c of stream) {
        chunks.push(c);
        total += c.length;
    }
    const out = new Uint8Array(total);
    let off = 0;
    for (const c of chunks) {
        out.set(c, off);
        off += c.length;
    }
    return out;
}

async function readStreamText(stream) {
    return new TextDecoder().decode(await readStreamBytes(stream));
}

const t = suite("interop_ssh");
let ssh = null;
let knownHostsPath = null;
let sshHost = "127.0.0.1";
let sshPort = 12222;
let sshUser = "dyna";

t.before(async () => {
    if (!LIVE) return;
    const keyPath = sys.getEnv("DYNA_INTEROP_SSH_KEY");
    if (!keyPath) throw new Error("DYNA_INTEROP_SSH_KEY is required when DYNA_INTEROP_RUN=1");
    const privKey = file.readFile(keyPath);
    const tmpBase = sys.getEnv("TMPDIR") || ".agent-work";
    knownHostsPath = `${tmpBase}/dyna_interop_kh_${sys.pid()}_${Math.random().toString(36).slice(2, 10)}`;
    sshHost = sys.getEnv("DYNA_INTEROP_SSH_HOST") || "127.0.0.1";
    sshPort = Number(sys.getEnv("DYNA_INTEROP_SSH_PORT") || "12222");
    sshUser = sys.getEnv("DYNA_INTEROP_SSH_USER") || "dyna";

    ssh = await SSHClient.connect({
        host: sshHost,
        port: sshPort,
        username: sshUser,
        privateKey: privKey,
        knownHosts: knownHostsPath,
        dyna: { hostKeyPolicy: "accept-new", handshakeTimeoutMs: 10000 },
    });
});

t.after(() => {
    if (ssh && !ssh.closed) ssh.close();
    if (knownHostsPath) {
        try { file.remove(new file.Path(knownHostsPath)); } catch (e) {}
    }
});

t.test("Ed25519 connect, exec stdout/stderr, and stdin pipe", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    a.ok(ssh.connected, "SSH client connected");
    a.ok(String(ssh.serverVersion || "").includes("OpenSSH"), "peer identifies as OpenSSH");

    const proc = await ssh.exec("printf 'hello-out'; printf 'hello-err' >&2");
    const [out, err, status] = await Promise.all([
        readStreamText(proc.stdout),
        readStreamText(proc.stderr),
        proc.exit,
    ]);
    a.eq(status.exitCode, 0);
    a.eq(out, "hello-out");
    a.eq(err, "hello-err");

    const cat = await ssh.exec("cat");
    await cat.write("piped-through-openssh");
    cat.end();
    const [catOut, catStatus] = await Promise.all([readStreamText(cat.stdout), cat.exit]);
    a.eq(catStatus.exitCode, 0);
    a.eq(catOut, "piped-through-openssh");
});

t.test("exec non-zero exit code (42), separated stdout/stderr, and 1 MiB stdout streaming", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);

    // 1. Non-zero exit code with separated stdout and stderr
    const failProc = await ssh.exec("printf 'out-line-1\\nout-line-2'; printf 'err-diag-42' >&2; exit 42");
    const [out1, err1, st1] = await Promise.all([
        readStreamText(failProc.stdout),
        readStreamText(failProc.stderr),
        failProc.exit,
    ]);
    a.eq(st1.exitCode, 42, "exec captures non-zero exit code 42");
    a.eq(out1, "out-line-1\nout-line-2");
    a.eq(err1, "err-diag-42");

    // 2. Large 1 MiB stdout streaming without truncation or window deadlock
    const bigProc = await ssh.exec("dd if=/dev/zero bs=4096 count=256 2>/dev/null | tr '\\000' 'Z'");
    const [bigOut, bigErr, bigSt] = await Promise.all([
        readStreamBytes(bigProc.stdout),
        readStreamText(bigProc.stderr),
        bigProc.exit,
    ]);
    a.eq(bigSt.exitCode, 0, "1 MiB stdout exec exits 0");
    a.eq(bigErr, "", "1 MiB stdout exec stderr is empty");
    a.eq(bigOut.length, 1024 * 1024, "1 MiB stdout received without truncation");
    const expected = new Uint8Array(1024 * 1024);
    expected.fill(0x5a); // 'Z'
    a.eq(SHA256Hex(bigOut), SHA256Hex(expected), "1 MiB stdout SHA-256 matches");
});

t.test("SFTP mkdir, write/read file, stat, readdir, rename, remove", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const sftp = await SFTPClient.open(ssh);
    const dir = `/tmp/dyna_sftp_${sys.pid()}_${Math.floor(Math.random() * 1e6)}`;
    const f1 = `${dir}/sample.txt`;
    const f2 = `${dir}/renamed.txt`;
    try {
        a.ok(sftp.version >= 3, "SFTP protocol version >= 3");
        await sftp.mkdir(dir);

        const wf = await sftp.open(f1, "w");
        await wf.write("sftp-interop-payload");
        await wf.close();

        const st = await sftp.stat(f1);
        a.ok(st.isFile, "stat reports regular file");
        a.eq(st.size, 20);

        await sftp.rename(f1, f2);
        const entries = await sftp.readdir(dir);
        a.ok(entries.some((e) => e.filename === "renamed.txt"), "readdir sees renamed file");

        const rf = await sftp.open(f2, "r");
        const parts = [];
        for (let chunk = await rf.read(); chunk !== null; chunk = await rf.read()) {
            parts.push(new TextDecoder().decode(chunk));
        }
        await rf.close();
        a.eq(parts.join(""), "sftp-interop-payload");
    } finally {
        await sftp.remove(f2).catch(() => {});
        await sftp.remove(f1).catch(() => {});
        await sftp.rmdir(dir).catch(() => {});
        await sftp.close().catch(() => {});
    }
});

t.test("SFTP full lifecycle: 1 MiB binary write/read, stat/lstat, symlink/readlink, chmod (setstat), rename, mkdir/rmdir/readdir", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const sftp = await SFTPClient.open(ssh);
    const dir = `/tmp/dyna_sftp_full_${sys.pid()}_${Math.floor(Math.random() * 1e6)}`;
    const subDir = `${dir}/nested`;
    const binPath = `${dir}/blob-1m.bin`;
    const renamedPath = `${dir}/blob-1m-renamed.bin`;
    const linkPath = `${dir}/blob-link`;

    const payload = new Uint8Array(1024 * 1024);
    for (let i = 0; i < payload.length; i++) payload[i] = (i * 53 + 19) & 0xff;
    const expectedSha = SHA256Hex(payload);

    try {
        await sftp.mkdir(dir);
        await sftp.mkdir(subDir);

        // 1 MiB binary pipelined write + read byte-for-byte
        await sftp.writeFile(binPath, payload, { mode: 0o600 });
        const readBack = await sftp.readFile(binPath);
        a.eq(readBack.length, payload.length, "SFTP 1 MiB binary length matches");
        a.eq(SHA256Hex(readBack), expectedSha, "SFTP 1 MiB binary SHA-256 matches byte-for-byte");

        // chmod via setstat + verify mode bits via stat
        await sftp.setstat(binPath, { mode: 0o640 });
        const stFile = await sftp.stat(binPath);
        a.ok(stFile.isFile, "stat sees regular file");
        a.eq(stFile.size, payload.length);
        a.eq((stFile.mode ?? 0) & 0o777, 0o640, "setstat chmod 0640 persisted on OpenSSH");

        // rename
        await sftp.rename(binPath, renamedPath);

        // symlink + lstat vs stat + readlink
        await sftp.symlink("blob-1m-renamed.bin", linkPath);
        const lst = await sftp.lstat(linkPath);
        a.ok(lst.isSymbolicLink, "lstat identifies symbolic link");
        const fst = await sftp.stat(linkPath);
        a.ok(fst.isFile, "stat follows symlink to target regular file");
        a.eq(fst.size, payload.length);
        const target = await sftp.readlink(linkPath);
        a.eq(target, "blob-1m-renamed.bin", "readlink returns exact symlink target");

        // readdir sees nested dir, renamed file, and symlink
        const names = (await sftp.readdir(dir)).map((e) => e.filename);
        a.ok(names.includes("nested"), "readdir includes nested dir");
        a.ok(names.includes("blob-1m-renamed.bin"), "readdir includes renamed 1 MiB file");
        a.ok(names.includes("blob-link"), "readdir includes symlink");

        // rmdir + remove cleanup verified
        await sftp.rmdir(subDir);
        await sftp.remove(linkPath);
        await sftp.remove(renamedPath);
        await sftp.rmdir(dir);
    } finally {
        await sftp.remove(linkPath).catch(() => {});
        await sftp.remove(renamedPath).catch(() => {});
        await sftp.remove(binPath).catch(() => {});
        await sftp.rmdir(subDir).catch(() => {});
        await sftp.rmdir(dir).catch(() => {});
        await sftp.close().catch(() => {});
    }
});

t.test("local TCP port forwarding (forwardLocal) through OpenSSH direct-tcpip tunnel", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    // Forward local ephemeral port through OpenSSH to remote 127.0.0.1:22 (sshd itself)
    // and verify the real remote OpenSSH banner arrives through the encrypted SSH tunnel.
    const fwd = ssh.forwardLocal({
        host: "127.0.0.1",
        port: 22,
        localHost: "127.0.0.1",
        localPort: 0,
    });
    a.eq(fwd.type, "local");
    a.ok(fwd.listenPort > 0, `forwardLocal bound ephemeral port ${fwd.listenPort}`);

    try {
        const banner = await new Promise((resolve, reject) => {
            let client = null;
            let acc = "";
            let settled = false;
            const done = (fn, val) => {
                if (settled) return;
                settled = true;
                clearTimeout(timer);
                try { if (client && !client.closed) client.close(); } catch (e) {}
                fn(val);
            };
            const timer = setTimeout(() => {
                done(reject, new Error("forwardLocal tunnel timeout waiting for remote banner"));
            }, 5000);
            client = TCPServer.connect({ host: "127.0.0.1", port: fwd.listenPort }, {
                connect(conn, err) {
                    if (err || !conn) {
                        done(reject, new Error(`tunnel TCP connect failed: ${err}`));
                    }
                },
                data(conn, bytes) {
                    acc += new TextDecoder().decode(bytes);
                    if (acc.includes("\n")) {
                        done(resolve, acc.trim());
                    }
                },
                close() {
                    if (acc.length > 0) done(resolve, acc.trim());
                    else done(reject, new Error("tunnel closed before receiving banner"));
                },
            });
        });

        a.ok(banner.startsWith("SSH-2.0-OpenSSH"), `received real OpenSSH banner through tunnel: ${banner}`);
        a.ok(fwd.connections >= 1, "forwardLocal recorded relayed connection");
    } finally {
        fwd.close();
        a.ok(fwd.closed, "forwardLocal closed cleanly");
    }
});

t.test("auth/security rejection: wrong Ed25519 private key rejected cleanly without hanging", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!sys.Which("ssh-keygen")) a.skip("ssh-keygen not found in PATH");

    const tmpBase = sys.getEnv("TMPDIR") || ".agent-work";
    const badKeyPath = `${tmpBase}/dyna_bad_ed25519_${sys.pid()}_${Math.floor(Math.random() * 1e6)}`;
    try {
        const kg = sys.Exec("ssh-keygen", ["-t", "ed25519", "-f", badKeyPath, "-N", "", "-q"], { timeoutMs: 5000 });
        a.eq(kg.code, 0, `ssh-keygen failed: ${kg.stderr}`);
        const badPrivKey = file.readFile(badKeyPath);

        let authErr = null;
        try {
            const badClient = await SSHClient.connect({
                host: sshHost,
                port: sshPort,
                username: sshUser,
                privateKey: badPrivKey,
                knownHosts: knownHostsPath,
                dyna: { hostKeyPolicy: "strict", handshakeTimeoutMs: 5000 },
            });
            badClient.close();
        } catch (e) {
            authErr = e;
        }
        a.ok(authErr instanceof Error, "wrong private key must reject");
        a.ok(String(authErr.message).startsWith("SSH: "), `rejection message starts with 'SSH: ' (got: ${authErr?.message})`);
        a.ok(!String(authErr.message).toLowerCase().includes("timed out"), `rejected by auth failure, not timeout (got: ${authErr?.message})`);
    } finally {
        try { file.remove(new file.Path(badKeyPath)); } catch (e) {}
        try { file.remove(new file.Path(`${badKeyPath}.pub`)); } catch (e) {}
    }
});

await t.run();

// covers: integration dyna:ftp.FtpServer -- real curl FTP client interop
import { FtpServer } from "dyna:ftp";
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 for live curl <-> FtpServer interop";
const CURL = sys.which("curl");
const OPENSSL = sys.which("openssl") || (file.exists("/opt/homebrew/bin/openssl") ? "/opt/homebrew/bin/openssl" : null);

function makePattern(len, seed = 17) {
    const buf = new Uint8Array(len);
    let x = seed >>> 0;
    for (let i = 0; i < len; i++) {
        x = (Math.imul(x, 1103515245) + 12345) >>> 0;
        buf[i] = (x >>> 24) & 0xff;
    }
    return buf;
}

function firstDiffIndex(a, b) {
    if (a.length !== b.length) return -2;
    for (let i = 0; i < a.length; i++) {
        if (a[i] !== b[i]) return i;
    }
    return -1;
}

async function drainBytes(stream) {
    const chunks = [];
    let total = 0;
    for await (const chunk of stream) {
        chunks.push(chunk);
        total += chunk.length;
    }
    const out = new Uint8Array(total);
    let off = 0;
    for (const c of chunks) {
        out.set(c, off);
        off += c.length;
    }
    return out;
}

async function runCurl(args, timeoutMs = 20000) {
    const proc = new sys.Spawn(CURL, args, {
        stdin: "ignore",
        stdout: "pipe",
        stderr: "pipe",
        timeoutMs,
    });
    try {
        const [stdout, stderr, res] = await Promise.all([
            drainBytes(proc.stdout),
            drainBytes(proc.stderr),
            proc.wait(),
        ]);
        return {
            code: res.code,
            signal: res.signal,
            timedOut: res.timedOut,
            stdout,
            stderrText: new TextDecoder().decode(stderr),
        };
    } finally {
        proc.close();
    }
}

const t = suite("interop_ftp");
let tmpDir = null;
let rootDir = null;
let workDir = null;
let srv = null;
let port = 0;

t.before(() => {
    if (!LIVE || !CURL) return;
    tmpDir = file.makeTempDir("dyna-interop-ftp-");
    rootDir = tmpDir.join("root");
    workDir = tmpDir.join("work");
    file.makeDir(rootDir);
    file.makeDir(workDir);

    srv = new FtpServer({
        host: "127.0.0.1",
        port: 0,
        tls: "none",
        limits: { loginDelayMs: 0, maxPerIp: 16 },
        onAuth(_session, { user, password }) {
            if (user === "interop" && password === "s3cr3t!") {
                return { root: rootDir.toString(), perms: "elradfmw" };
            }
            return false;
        },
    });
    port = srv.listen();
});

t.after(() => {
    if (srv && !srv.closed) {
        srv.close();
        srv = null;
    }
    if (tmpDir) {
        file.removeAll(tmpDir);
        tmpDir = null;
    }
});

t.test("curl binary upload (-T), download, and byte-for-byte equality", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!CURL) a.skip("curl binary not found on PATH");

    const payload = makePattern(65536, 31);
    const localIn = workDir.join("upload.bin").toString();
    file.writeFile(localIn, payload);

    const up = await runCurl([
        "-sS",
        "--fail",
        "--user", "interop:s3cr3t!",
        "-T", localIn,
        `ftp://127.0.0.1:${port}/binary.dat`,
    ]);
    a.eq(up.code, 0, `curl upload failed: ${up.stderrText}`);
    a.ok(file.exists(rootDir.join("binary.dat")), "uploaded file exists in FTP root");

    const dl = await runCurl([
        "-sS",
        "--fail",
        "--user", "interop:s3cr3t!",
        `ftp://127.0.0.1:${port}/binary.dat`,
    ]);
    a.eq(dl.code, 0, `curl download failed: ${dl.stderrText}`);
    a.eq(dl.stdout.length, payload.length, "downloaded byte count matches");
    a.eq(firstDiffIndex(dl.stdout, payload), -1, "downloaded bytes match uploaded payload byte-for-byte");
});

t.test("curl subdirectory lifecycle via -Q (MKD, upload, CWD/list, RNFR/RNTO, DELE, RMD)", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!CURL) a.skip("curl binary not found on PATH");

    const mkd = await runCurl([
        "-sS",
        "--fail",
        "--user", "interop:s3cr3t!",
        "-Q", "MKD /lifecycle",
        `ftp://127.0.0.1:${port}/`,
    ]);
    a.eq(mkd.code, 0, `MKD failed: ${mkd.stderrText}`);
    a.ok(file.exists(rootDir.join("lifecycle")), "subdirectory created");

    const localTxt = workDir.join("note.txt").toString();
    file.writeFile(localTxt, "ftp-lifecycle-payload-v1\n");
    const up = await runCurl([
        "-sS",
        "--fail",
        "--user", "interop:s3cr3t!",
        "-T", localTxt,
        `ftp://127.0.0.1:${port}/lifecycle/orig.txt`,
    ]);
    a.eq(up.code, 0, `upload into subdir failed: ${up.stderrText}`);

    const ls = await runCurl([
        "-sS",
        "--fail",
        "--user", "interop:s3cr3t!",
        `ftp://127.0.0.1:${port}/lifecycle/`,
    ]);
    a.eq(ls.code, 0, `LIST subdir failed: ${ls.stderrText}`);
    a.ok(new TextDecoder().decode(ls.stdout).includes("orig.txt"), "subdir listing includes orig.txt");

    const ren = await runCurl([
        "-sS",
        "--fail",
        "--user", "interop:s3cr3t!",
        "-Q", "RNFR /lifecycle/orig.txt",
        "-Q", "RNTO /lifecycle/renamed.txt",
        `ftp://127.0.0.1:${port}/lifecycle/`,
    ]);
    a.eq(ren.code, 0, `RNFR/RNTO failed: ${ren.stderrText}`);
    a.ok(!file.exists(rootDir.join("lifecycle/orig.txt")), "old name gone after rename");
    a.ok(file.exists(rootDir.join("lifecycle/renamed.txt")), "new name exists after rename");

    const dl = await runCurl([
        "-sS",
        "--fail",
        "--user", "interop:s3cr3t!",
        `ftp://127.0.0.1:${port}/lifecycle/renamed.txt`,
    ]);
    a.eq(dl.code, 0, `download renamed file failed: ${dl.stderrText}`);
    a.eq(new TextDecoder().decode(dl.stdout), "ftp-lifecycle-payload-v1\n");

    const del = await runCurl([
        "-sS",
        "--fail",
        "--user", "interop:s3cr3t!",
        "-Q", "DELE /lifecycle/renamed.txt",
        "-Q", "RMD /lifecycle",
        `ftp://127.0.0.1:${port}/`,
    ]);
    a.eq(del.code, 0, `DELE/RMD failed: ${del.stderrText}`);
    a.ok(!file.exists(rootDir.join("lifecycle")), "subdirectory removed after RMD");
});

t.test("curl resume (REST via -C <offset>) returns exact byte suffix", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!CURL) a.skip("curl binary not found on PATH");

    const payload = makePattern(262144, 99);
    file.writeFile(rootDir.join("resume.bin"), payload);

    for (const offset of [131072, 77777]) {
        const dl = await runCurl([
            "-sS",
            "--fail",
            "--user", "interop:s3cr3t!",
            "-C", String(offset),
            `ftp://127.0.0.1:${port}/resume.bin`,
        ]);
        a.eq(dl.code, 0, `curl -C ${offset} failed: ${dl.stderrText}`);
        const expected = payload.subarray(offset);
        a.eq(dl.stdout.length, expected.length, `resume@${offset} byte length`);
        a.eq(firstDiffIndex(dl.stdout, expected), -1, `resume@${offset} exact byte suffix`);
    }
});

t.test("curl large 4 MiB upload and download (sendfile + backpressure) byte-for-byte", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!CURL) a.skip("curl binary not found on PATH");

    const SIZE = 4 * 1024 * 1024;
    const payload = makePattern(SIZE, 404);
    const localIn = workDir.join("large_4m.bin").toString();
    file.writeFile(localIn, payload);

    const up = await runCurl([
        "-sS",
        "--fail",
        "--user", "interop:s3cr3t!",
        "-T", localIn,
        `ftp://127.0.0.1:${port}/large_4m.bin`,
    ], 30000);
    a.eq(up.code, 0, `4 MiB upload failed: ${up.stderrText}`);
    const onDisk = file.readBytes(rootDir.join("large_4m.bin"));
    a.eq(onDisk.length, SIZE, "uploaded 4 MiB size on disk");
    a.eq(firstDiffIndex(onDisk, payload), -1, "uploaded 4 MiB matches byte-for-byte");

    const dl = await runCurl([
        "-sS",
        "--fail",
        "--user", "interop:s3cr3t!",
        `ftp://127.0.0.1:${port}/large_4m.bin`,
    ], 30000);
    a.eq(dl.code, 0, `4 MiB download failed: ${dl.stderrText}`);
    a.eq(dl.stdout.length, SIZE, "downloaded 4 MiB size");
    a.eq(firstDiffIndex(dl.stdout, payload), -1, "downloaded 4 MiB matches byte-for-byte");
});

t.test("curl 4 concurrent 512 KiB downloads simultaneously", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!CURL) a.skip("curl binary not found on PATH");

    const SIZE = 512 * 1024;
    const payloads = [];
    for (let i = 0; i < 4; i++) {
        const p = makePattern(SIZE, 1000 + i * 37);
        payloads.push(p);
        file.writeFile(rootDir.join(`conc_${i}.bin`), p);
    }

    const results = await Promise.all(
        payloads.map((_, i) =>
            runCurl([
                "-sS",
                "--fail",
                "--user", "interop:s3cr3t!",
                `ftp://127.0.0.1:${port}/conc_${i}.bin`,
            ], 30000),
        ),
    );

    for (let i = 0; i < 4; i++) {
        a.eq(results[i].code, 0, `concurrent download ${i} failed: ${results[i].stderrText}`);
        a.eq(results[i].stdout.length, SIZE, `concurrent download ${i} length`);
        a.eq(firstDiffIndex(results[i].stdout, payloads[i]), -1, `concurrent download ${i} exact bytes`);
    }
});

t.test("FTPS Explicit TLS (curl --ssl-reqd -k) upload and download", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!CURL) a.skip("curl binary not found on PATH");
    if (!OPENSSL) a.skip("openssl binary not found on PATH");

    const certPath = tmpDir.join("ftps_cert.pem").toString();
    const keyPath = tmpDir.join("ftps_key.pem").toString();
    const gen = sys.exec(
        OPENSSL,
        [
            "req", "-x509",
            "-newkey", "ec",
            "-pkeyopt", "ec_paramgen_curve:prime256v1",
            "-nodes",
            "-subj", "/CN=127.0.0.1",
            "-days", "1",
            "-keyout", keyPath,
            "-out", certPath,
        ],
        { encoding: "utf8", timeoutMs: 10000 },
    );
    a.eq(gen.code, 0, `openssl cert generation failed: ${gen.stderr}`);

    const tlsSrv = new FtpServer({
        host: "127.0.0.1",
        port: 0,
        tls: "explicit",
        cert: certPath,
        key: keyPath,
        limits: { loginDelayMs: 0 },
        onAuth(_session, { user, password }) {
            if (user === "interop" && password === "s3cr3t!") {
                return { root: rootDir.toString(), perms: "elradfmw" };
            }
            return false;
        },
    });
    const tlsPort = tlsSrv.listen();
    try {
        const payload = makePattern(65536, 777);
        const localIn = workDir.join("ftps_in.bin").toString();
        file.writeFile(localIn, payload);

        const up = await runCurl([
            "-sS",
            "--fail",
            "--ssl-reqd",
            "-k",
            "--user", "interop:s3cr3t!",
            "-T", localIn,
            `ftp://127.0.0.1:${tlsPort}/ftps_payload.bin`,
        ]);
        a.eq(up.code, 0, `FTPS upload failed: ${up.stderrText}`);

        const dl = await runCurl([
            "-sS",
            "--fail",
            "--ssl-reqd",
            "-k",
            "--user", "interop:s3cr3t!",
            `ftp://127.0.0.1:${tlsPort}/ftps_payload.bin`,
        ]);
        a.eq(dl.code, 0, `FTPS download failed: ${dl.stderrText}`);
        a.eq(firstDiffIndex(dl.stdout, payload), -1, "FTPS downloaded bytes match byte-for-byte");
    } finally {
        tlsSrv.close();
    }
});

t.test("Error paths: bad password, missing file (550), and path traversal rejected cleanly", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!CURL) a.skip("curl binary not found on PATH");

    // 1) Bad password
    const beforeFails = srv.stats().loginFailures;
    const bad = await runCurl([
        "-sS",
        "--user", "interop:wrong-password",
        `ftp://127.0.0.1:${port}/`,
    ]);
    a.ok(bad.code !== 0, `expected non-zero curl exit code on bad credentials, got ${bad.code}`);
    a.ok(srv.stats().loginFailures >= beforeFails + 1, "server recorded login failure");

    // 2) Missing file (550)
    const missing = await runCurl([
        "-sS",
        "--fail",
        "--user", "interop:s3cr3t!",
        `ftp://127.0.0.1:${port}/does-not-exist-anywhere.bin`,
    ]);
    a.ok(missing.code !== 0, `expected non-zero curl exit on missing file, got ${missing.code}`);

    // 3) Path traversal rejected cleanly
    const trav = await runCurl([
        "-sS",
        "--fail",
        "--path-as-is",
        "--user", "interop:s3cr3t!",
        `ftp://127.0.0.1:${port}/../../etc/passwd`,
    ]);
    a.ok(trav.code !== 0, `expected non-zero curl exit on path traversal, got ${trav.code}`);
    const travText = new TextDecoder().decode(trav.stdout);
    a.ok(!travText.includes("root:"), "path traversal must never leak /etc/passwd");
});

await t.run();

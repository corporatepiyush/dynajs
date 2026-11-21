// tests/imap/greenmail.js -- GreenMail 2.1.15 standalone (IMAP4rev1 + POP3 + SMTP reference test server, Java) as a FOREGROUND
// child on private 127.0.0.1 ports, closed by the suite (rule 15). The jar is not in the repo: GREENMAIL_JAR or
// .agent-work/tools/greenmail/greenmail-standalone-2.1.15.jar (Maven Central com.icegreen:greenmail-standalone), pinned by
// sha256 below; a missing java/jar is { missing: true } (the suite skips), a sha mismatch, busy port or failed start is a failure.
// startGreenmail({ imap, imaps, smtp, api, pop3, pop3s, users }) -> { ok, why, busy, imap, imaps, smtp, pop3, pop3s, ca, stop() }; pickGreenmail() tries per-pid port quads (rule 20). imaps serves a
// localhost certificate made here (ca = its PEM), not GreenMail's built-in one (CN without a hostname, no SAN).
import { Spawn, Exec, Which } from "dyna:sys";
import * as sys from "dyna:sys";

export const GREENMAIL_SHA256 = "91d58798698cac357f015365240383b936ced2f2a1a9f7db37d9e3e1a31391b1";
const sh = (cmd) => Exec("/bin/sh", ["-c", cmd], { timeoutMs: 30000, encoding: "utf8" });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const open = (p) => sh(`nc -z 127.0.0.1 ${p} >/dev/null 2>&1`).code === 0;

function findJava() {
    for (const p of ["/opt/homebrew/opt/openjdk/bin/java", "/usr/local/opt/openjdk/bin/java"]) if (sh(`test -x '${p}'`).code === 0) return p;
    const w = Which("java");
    return w && sh(`'${w}' -version >/dev/null 2>&1`).code === 0 ? w : null;
}

function findJar() {
    const cwd = sys.cwd();
    const c = sys.getEnv("GREENMAIL_JAR") || `${cwd}/.agent-work/tools/greenmail/greenmail-standalone-2.1.15.jar`;
    return sh(`test -f '${c}'`).code === 0 ? c : null;
}

export async function startGreenmail(o) {
    const java = findJava(), jar = findJar();
    if (!java) return { ok: false, missing: true, why: "java is not installed" };
    if (!jar) return { ok: false, missing: true, why: "GreenMail jar missing (set GREENMAIL_JAR)" };
    const sum = sh(`shasum -a 256 '${jar}'`).stdout.slice(0, 64);
    if (sum !== GREENMAIL_SHA256) return { ok: false, why: "GreenMail jar sha256 mismatch: " + sum };
    for (const p of [o.imap, o.imaps, o.smtp, o.api, o.pop3, o.pop3s]) if (open(p)) return { ok: false, busy: true, why: "port " + p + " is busy" };
    const base = (sys.getEnv("TMPDIR") || ".obj/svc-tmp").replace(/\/+$/, "");
    const dir = `${base}/dj-test-service-greenmail-${o.imap}-${sys.pid()}`;
    const mk = sh(`rm -rf '${dir}' && mkdir -p '${dir}' && cd '${dir}' && openssl req -x509 -newkey rsa:2048 -nodes -keyout key.pem -out cert.pem -days 2 -subj /CN=localhost -addext subjectAltName=DNS:localhost,IP:127.0.0.1 >/dev/null 2>&1 && openssl pkcs12 -export -in cert.pem -inkey key.pem -name greenmail -passout pass:changeit -out ks.p12 >/dev/null 2>&1`);
    if (mk.code !== 0) { sh(`rm -rf '${dir}'`); return { ok: false, why: "openssl could not make the keystore" }; }
    const users = (o.users || ["user:pencil@example.test"]).join(",");
    const args = [`-Dgreenmail.imap.port=${o.imap}`, `-Dgreenmail.imaps.port=${o.imaps}`, `-Dgreenmail.smtp.port=${o.smtp}`, `-Dgreenmail.api.port=${o.api}`, `-Dgreenmail.pop3.port=${o.pop3}`, `-Dgreenmail.pop3s.port=${o.pop3s}`,
        "-Dgreenmail.hostname=127.0.0.1", `-Dgreenmail.users=${users}`, "-Dgreenmail.users.login=local_part",
        `-Dgreenmail.tls.keystore.file=${dir}/ks.p12`, "-Dgreenmail.tls.keystore.password=changeit", "-Xmx256m", "-jar", jar];
    const child = new Spawn("/bin/sh", ["-c", `exec '${java}' ${args.map((a) => `'${a}'`).join(" ")} >'${dir}/greenmail.log' 2>&1`]);
    const stop = async () => {
        const done = child.wait();
        try { child.kill("SIGTERM"); } catch (e) {}
        const ok = await Promise.race([done.then(() => true), new Promise((r) => setTimeout(() => r(false), 5000))]);
        if (!ok) { try { child.kill("SIGKILL"); } catch (e) {} await done; }
        sh(`rm -rf '${dir}'`);
    };
    const up = () => [o.imap, o.imaps, o.smtp, o.pop3, o.pop3s].every(open);
    for (let i = 0; i < 300 && !up(); i++) await sleep(50);
    if (!up()) {
        const log = sh(`tail -5 '${dir}/greenmail.log'`).stdout;
        await stop();
        return { ok: false, why: "GreenMail did not listen: " + log };
    }
    return { ok: true, imap: o.imap, imaps: o.imaps, smtp: o.smtp, pop3: o.pop3, pop3s: o.pop3s, ca: `${dir}/cert.pem`, dir, stop };
}

export async function pickGreenmail(users) {
    let r = null;
    for (let k = 0; k < 16; k++) {
        const b = 20000 + ((sys.pid() + k * 131) % 1400) * 8;
        r = await startGreenmail({ imap: b, imaps: b + 1, smtp: b + 2, api: b + 3, pop3: b + 4, pop3s: b + 5, users });
        if (r.ok || !r.busy) return r;
    }
    return r;
}

// tests/imap/dovecot.js -- Dovecot 2.4 (Homebrew; reference IMAP4rev1 server with IDLE, CONDSTORE, QRESYNC, BINARY, SCRAM) as a
// FOREGROUND unprivileged child on private 127.0.0.1 ports, closed by the suite (rule 15). No sudo, no system file: the config,
// cert, users, maildir and logs live in a per-suite dir under TMPDIR; base_dir (unix sockets, 104-octet sun_path) under the
// per-user DARWIN_USER_TEMP_DIR when TMPDIR is too long. macOS only needs one shim: the master's setrlimit(RLIMIT_DATA/AS) fails
// for a non-root user, so a 6-line __interpose dylib built here with cc makes those two calls a no-op (DYLD_INSERT_LIBRARIES on the
// dovecot binary itself, passed to children by import_environment); interpose: false runs without it (the control: start fails).
// startDovecot({ imap, imaps, interpose }) -> { ok, missing, busy, why, imap, imaps, ca, dir, children(), stop() };
// pickDovecot() tries per-pid port pairs (rule 20). A missing dovecot/cc/openssl/nc is { missing: true } (skip); anything else fails.
import * as file from "dyna:file";
import { Spawn, Exec, Which } from "dyna:sys";
import { readOrNull } from "../lib/sysio.js";
import * as sys from "dyna:sys";

const sh = (cmd) => Exec("/bin/sh", ["-c", cmd], { timeoutMs: 30000, encoding: "utf8" });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const open = (p) => sh(`nc -z 127.0.0.1 ${p} >/dev/null 2>&1`).code === 0;
const write = (p, s) => { try { file.writeFile(p, s); } catch (e) { throw new Error("dovecot.js: cannot write " + p); } };
const SHIM = `#include <sys/resource.h>
int dv_setrlimit(int r, const struct rlimit* l);
int dv_setrlimit(int r, const struct rlimit* l) { return r == RLIMIT_DATA || r == RLIMIT_AS ? 0 : setrlimit(r, l); }
__attribute__((used)) static struct { const void* n; const void* o; } dv_interpose[] __attribute__((section("__DATA,__interpose"))) = {
    { (const void*)dv_setrlimit, (const void*)setrlimit } };
`;

function findDovecot() {
    for (const p of ["/opt/homebrew/sbin/dovecot", "/usr/local/sbin/dovecot"]) if (sh(`test -x '${p}'`).code === 0) return p;
    return Which("dovecot");
}

function conf(d, base, o) {
    const u = sh("id -un").stdout.trim(), g = sh("id -gn").stdout.trim(), uid = sh("id -u").stdout.trim(), gid = sh("id -g").stdout.trim();
    return `dovecot_config_version = 2.4.0
dovecot_storage_version = 2.4.0
base_dir = ${base}
state_dir = ${d}/state
log_path = ${d}/dovecot.log
${o.extra || ""}import_environment {
  DYLD_INSERT_LIBRARIES = %{env:DYLD_INSERT_LIBRARIES}
}
default_internal_user = ${u}
default_internal_group = ${g}
default_login_user = ${u}
protocols = imap
listen = 127.0.0.1
ssl = yes
ssl_server_cert_file = ${d}/cert.pem
ssl_server_key_file = ${d}/key.pem
auth_allow_cleartext = yes
auth_mechanisms = plain login scram-sha-1 scram-sha-256
passdb passwd-file {
  passwd_file_path = ${d}/users
}
userdb static {
  fields {
    uid = ${uid}
    gid = ${gid}
    home = ${d}/home/%{user}
  }
}
mail_driver = maildir
mail_path = ~/Maildir
service imap-login {
  chroot =
${o.loginExtra || ""}  inet_listener imap {
    port = ${o.imap}
  }
  inet_listener imaps {
    port = ${o.imaps}
    ssl = yes
  }
}
`;
}

export async function startDovecot(o) {
    const bin = findDovecot();
    if (!bin) return { ok: false, missing: true, why: "dovecot is not installed (brew install dovecot)" };
    for (const t of ["cc", "openssl", "nc"]) if (!Which(t)) return { ok: false, missing: true, why: t + " is not installed" };
    for (const p of [o.imap, o.imaps]) if (open(p)) return { ok: false, busy: true, why: "port " + p + " is busy" };
    const tmp = (sys.getEnv("TMPDIR") || ".obj/svc-tmp").replace(/\/+$/, "");
    const d = `${tmp}/dj-test-service-dovecot-${o.imap}-${sys.pid()}`;
    let base = `${d}/run`;
    if (base.length + 64 > 104) {
        const ut = sh("getconf DARWIN_USER_TEMP_DIR 2>/dev/null").stdout.trim().replace(/\/+$/, "");
        if (!ut) return { ok: false, why: "TMPDIR is too long for dovecot sockets and there is no DARWIN_USER_TEMP_DIR" };
        base = `${ut}/djdv-${o.imap}-${sys.pid()}`;
    }
    const rm = () => sh(`rm -rf '${d}' '${base}'`);
    const mk = sh(`rm -rf '${d}' '${base}' && mkdir -p '${d}/state' '${d}/home' '${base}' && cd '${d}' && openssl req -x509 -newkey rsa:2048 -nodes -keyout key.pem -out cert.pem -days 2 -subj /CN=localhost -addext subjectAltName=DNS:localhost,IP:127.0.0.1 >/dev/null 2>&1`);
    if (mk.code !== 0) { rm(); return { ok: false, why: "openssl could not make the certificate" }; }
    write(`${d}/users`, "user:{PLAIN}pencil::::::\n");
    write(`${d}/dovecot.conf`, conf(d, base, o));
    const env = { PATH: sys.getEnv("PATH") || "/usr/bin:/bin", HOME: d };
    if (o.interpose !== false && sh("uname -s").stdout.trim() === "Darwin") {
        write(`${d}/nolimit.c`, SHIM);
        const cc = sh(`cc -dynamiclib -o '${d}/nolimit.dylib' '${d}/nolimit.c' 2>&1`);
        if (cc.code !== 0) { rm(); return { ok: false, why: "cc could not build the setrlimit shim: " + cc.stdout }; }
        env.DYLD_INSERT_LIBRARIES = `${d}/nolimit.dylib`;
    }
    write(`${d}/dovecot.log`, "");
    const child = new Spawn(bin, ["-F", "-c", `${d}/dovecot.conf`], { env });
    let kids = [];
    const children = () => sh(`pgrep -P ${child.pid} 2>/dev/null`).stdout.split(/\s+/).filter(Boolean).map(Number);
    const stop = async () => {
        if (child.pid > 0) kids = children();
        const done = child.wait();
        try { child.kill("SIGTERM"); } catch (e) {}
        let timer;
        const ok = await Promise.race([done.then(() => true), new Promise((res) => { timer = setTimeout(() => res(false), 5000); })]).finally(() => clearTimeout(timer));
        if (!ok) { try { child.kill("SIGKILL"); } catch (e) {} await done; }
        let alive = [];
        for (let i = 0; i < 60; i++) {
            alive = kids.filter((p) => sh(`kill -0 ${p} 2>/dev/null`).code === 0);
            if (!alive.length) break;
            await sleep(50);
        }
        for (const p of alive) sh(`kill -9 ${p} 2>/dev/null`);
        rm();
        return { children: kids.length, survivors: alive };
    };
    const greet = () => sh(`printf 'a LOGOUT\\r\\n' | nc -w 1 127.0.0.1 ${o.imap} 2>/dev/null | head -1`).stdout;
    let g = "";
    for (let i = 0; i < 200 && !child.exited; i++) {
        if (/ (Fatal|Panic): |command startup failed/.test(readOrNull(`${d}/dovecot.log`) || "")) break;
        if (open(o.imap) && open(o.imaps)) {
            g = greet();
            if (/^\* OK /.test(g) && !/Waiting for authentication/i.test(g)) break;
        }
        await sleep(50);
    }
    if (child.exited || !/^\* OK /.test(g) || /Waiting for authentication/i.test(g)) {
        const log = sh(`grep -E "Fatal|Panic|startup failed" '${d}/dovecot.log' 2>/dev/null`).stdout;
        const exited = child.exited;
        const code = exited ? (await child.wait()).code : "none";
        const err = exited ? await readAllText(child.stderr) : "";
        await stop();
        return { ok: false, exited, why: `dovecot did not serve (exit ${code}): ${(err + log).trim().slice(0, 600)}` };
    }
    return { ok: true, imap: o.imap, imaps: o.imaps, ca: `${d}/cert.pem`, dir: d, pid: child.pid, children, stop };
}

async function readAllText(p) {
    let s = "";
    try { for await (const b of p) { s += new TextDecoder().decode(b); if (s.length > 4096) break; } } catch (e) {}
    return s;
}

export async function pickDovecot(o = {}) {
    let r = null, panics = 0;
    for (let k = 0; k < 16; k++) {
        const b = 30000 + ((sys.pid() + k * 131) % 2000) * 2;
        r = await startDovecot({ imap: b, imaps: b + 1, ...o });
        if (r.ok) return r;
        if (!r.busy && !(o.interpose !== false && panics < 3 && /anvil: Panic/.test(r.why || ""))) return r;
        if (!r.busy) { panics++; console.log(`dovecot: its anvil process panicked at startup (attempt ${panics} of 3, dovecot bug under parallel load, not ours); starting again on new ports`); }
    }
    return r;
}

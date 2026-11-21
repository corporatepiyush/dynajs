// Shared helpers for the dyna:ssh agent suites: a raw ssh-agent protocol client over a unix socket (draft-miller-ssh-agent framing: uint32 length,
// then the message) that sends whole or hand-made frames and collects every reply until the agent closes, and a scripted JS agent that answers
// each request through a handler (a reply frame, nothing, or closing the socket) so the dyna:ssh client meets agents that misbehave, hang or die,
// and signs sk-ssh-ed25519@openssh.com requests the way a security key would (flags and counter over SHA256(application) and SHA256(data)).
import { TCPServer } from "dyna:net";
import { SHA256 } from "dyna:hash";
import { Ed25519Sign } from "dyna:crypto";
import { W, R } from "./fake_server.js";
import * as sys from "dyna:sys";
import * as file from "dyna:file";

export const AG = { FAILURE: 5, SUCCESS: 6, REQ_IDS: 11, IDS: 12, SIGN: 13, SIGN_RESP: 14, ADD: 17, REMOVE: 18, REMOVE_ALL: 19, LOCK: 22, UNLOCK: 23, ADD_C: 25, EXT: 27 };
const te = new TextEncoder();

export const frame = (body) => new W().str(body).done();

// A unix socket address holds 103 path bytes on macOS (107 on Linux) and a runner TMPDIR (or a deep work tree) can be longer, so socket
// paths go under the dir itself when they fit, else relative to the cwd, else under a private 0700 dir in the socket root, which
// sockDirsRemove() deletes. The root is $DYNA_TEST_SOCK_ROOT, a short dir the runner or agent owns (created here, never /tmp);
// unset, a path that needs it throws naming the variable (fail closed). It must be short: TMPDIR is the long part.
export const sockRoot = () => (sys.getEnv("DYNA_TEST_SOCK_ROOT") || "").replace(/\/+$/, "");
export const SOCK_NAME_MAX = 24;
const sockDirs = [];
export function sockDir(dir) {
    if (dir.length + SOCK_NAME_MAX <= 103) return dir;
    const cwd = sys.cwd();
    if (cwd && dir.startsWith(cwd + "/") && dir.length - cwd.length + SOCK_NAME_MAX <= 103) return dir.slice(cwd.length + 1);
    const root = sockRoot();
    if (!root) throw new Error("sockDir: " + dir + " does not fit sun_path; set DYNA_TEST_SOCK_ROOT to a short directory you own");
    if (!file.exists(root)) file.makeDir(root, { recursive: true, mode: 0o700 });
    for (let i = 0; i < 16; i++) {
        const d = root + "/dsa-" + sys.pid() + "-" + Math.floor(Math.random() * 1e9).toString(36);
        try { file.makeDir(d, { mode: 0o700 }); } catch (e) { continue; }
        const st = file.lstat(d);
        if (!st.isDir || st.isSymlink || (st.mode & 0o077) !== 0) throw new Error("sockDir: " + d + " is not a private directory");
        sockDirs.push(d);
        return d;
    }
    throw new Error("no unix-socket-sized directory for " + dir + " (16 tries under " + root + ")");
}
export function sockDirsRemove(only) {
    for (let i = sockDirs.length - 1; i >= 0; i--) {
        const d = sockDirs[i];
        if (only !== undefined && d !== only) continue;
        sockDirs.splice(i, 1);
        try { file.removeAll(d); } catch (e) { }
    }
}
export const cat = (...a) => { const w = new W(); for (const x of a) w.raw(x); return w.done(); };

export function edBlob(pub) { return new W().str("ssh-ed25519").str(pub).done(); }
export function skBlob(pub, app = "ssh:") { return new W().str("sk-ssh-ed25519@openssh.com").str(pub).str(app).done(); }
export function addEd(kp, comment = "raw", type = AG.ADD) { return new W().u8(type).str("ssh-ed25519").str(kp.publicKey).str(cat(kp.privateKey, kp.publicKey)).str(comment).done(); }
export function addSk(pub, comment = "sk", type = AG.ADD) { return new W().u8(type).str("sk-ssh-ed25519@openssh.com").str(pub).str("ssh:").u8(1).str(Uint8Array.of(1, 2, 3, 4)).str("").str(comment).done(); }

export function rawAgent(path) {
    return new Promise((resolve, reject) => {
        let buf = new Uint8Array(0);
        const replies = [];
        const waiters = [];
        let closed = false;
        const pump = () => {
            while (buf.length >= 4) {
                const n = new R(buf).u32();
                if (buf.length < 4 + n) break;
                replies.push(buf.slice(4, 4 + n));
                buf = buf.slice(4 + n);
            }
            while (waiters.length && (replies.length || closed)) waiters.shift()(replies.length ? replies.shift() : null);
        };
        const cli = TCPServer.connect({ path }, {
            connect: (conn, err) => {
                if (!conn) { reject(new Error("agent connect: " + err)); return; }
                resolve({
                    send(bytes) { conn.write(bytes); },
                    next() { return new Promise((r) => { waiters.push(r); pump(); }); },
                    async req(body) { conn.write(frame(body)); return this.next(); },
                    get closed() { return closed; },
                    close() { try { conn.close(); } catch {} try { cli.close(); } catch {} },
                });
            },
            data: (conn, bytes) => { buf = cat(buf, bytes); pump(); },
            close: () => { closed = true; pump(); },
        });
    });
}

export function skSign(seed, app, data, flags = 1, counter = 7) {
    const sig = Ed25519Sign(seed, cat(SHA256(te.encode(app)), new W().u8(flags).u32(counter).done(), SHA256(data)));
    return new W().str("sk-ssh-ed25519@openssh.com").str(sig).u8(flags).u32(counter).done();
}

export function edSign(seed, data) { return new W().str("ssh-ed25519").str(Ed25519Sign(seed, data)).done(); }

export function scriptedAgent(path, handler) {
    const s = new TCPServer({ path });
    const seen = [];
    s.start({
        connect: (conn) => { conn.buf = new Uint8Array(0); },
        data: (conn, bytes) => {
            conn.buf = cat(conn.buf, bytes);
            while (conn.buf.length >= 4) {
                const n = new R(conn.buf).u32();
                if (conn.buf.length < 4 + n) break;
                const msg = conn.buf.slice(4, 4 + n);
                conn.buf = conn.buf.slice(4 + n);
                seen.push(msg[0]);
                const out = handler(msg, new R(msg, 1));
                if (out === "close") { conn.close(); return; }
                if (out) conn.write(out.raw ? out.raw : frame(out));
            }
        },
    });
    return { server: s, seen, close() { try { s.close(); } catch {} } };
}

export function idsAnswer(list) {
    const w = new W().u8(AG.IDS).u32(list.length);
    for (const [blob, comment] of list) w.str(blob).str(comment || "");
    return w.done();
}

// ftp_util.js -- shared helpers for tests/ftp suites: a rooted temp tree, an FtpServer with a fixed login, a raw control
// client that parses RFC 959 4.2 replies (multi-line included), a raw passive data client and an async curl runner.
import { Spawn } from "dyna:sys";
import { TCPServer } from "dyna:net";
import { makeTempDir, writeFile, makeDir, removeAll, exists } from "dyna:file";
import { FtpServer } from "dyna:ftp";

export const CURL = exists("/System/Library") ? "/opt/homebrew/bin/curl" : "/usr/bin/curl";
export const te = new TextEncoder();
export const td = new TextDecoder();

export function latin1(u8) {
    let s = "";
    for (let i = 0; i < u8.length; i += 8192) s += String.fromCharCode.apply(null, u8.subarray(i, i + 8192));
    return s;
}

export function bytes(s) {
    const u = new Uint8Array(s.length);
    for (let i = 0; i < s.length; i++) u[i] = s.charCodeAt(i) & 255;
    return u;
}

export function pattern(n, seed = 7) {
    const u = new Uint8Array(n);
    let x = seed >>> 0;
    for (let i = 0; i < n; i++) {
        x = (Math.imul(x, 1103515245) + 12345) >>> 0;
        u[i] = x >>> 24;
    }
    return u;
}

export function sameBytes(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

export function mkRoot(files = {}) {
    const root = String(makeTempDir("ftp"));
    makeDir(root + "/pub");
    writeFile(root + "/hello.txt", "hello world\n");
    writeFile(root + "/pub/a.bin", pattern(1000));
    for (const [k, v] of Object.entries(files)) {
        const p = root + "/" + k;
        const d = p.slice(0, p.lastIndexOf("/"));
        if (!exists(d)) makeDir(d, { recursive: true });
        writeFile(p, v);
    }
    return root;
}

export function rmRoot(root) {
    if (root) removeAll(root);
}

export function server(root, opts = {}) {
    const s = new FtpServer({
        host: "127.0.0.1",
        port: 0,
        onAuth: (sess, l) => (l.user === "u" && l.password === "p" ? { root, perms: "elradfmw" } : l.user === "ro" && l.password === "p" ? { root } : false),
        ...opts,
        limits: { loginDelayMs: 0, ...(opts.limits || {}) },
    });
    s.listen();
    return s;
}

export function ctl(port, host = "127.0.0.1", tls = undefined) {
    let buf = "", closed = false, waiter = null, connErr = null;
    const replies = [];
    let conn = null;
    const ready = new Promise((res, rej) => {
        TCPServer.connect({ host, port, connectTimeoutMs: 5000, tls }, {
            connect: (c, err) => { if (!c) { connErr = err; rej(new Error("connect: " + err)); } else { conn = c; res(); } },
            data: (c, b) => { buf += latin1(b); parse(); },
            close: () => { closed = true; parse(); },
        });
    });
    function parse() {
        for (;;) {
            const m = /^(\d{3})([ -])/.exec(buf);
            if (!m) break;
            let end;
            if (m[2] === " ") {
                end = buf.indexOf("\r\n");
                if (end < 0) break;
                replies.push({ code: +m[1], text: buf.slice(4, end), raw: buf.slice(0, end + 2) });
                buf = buf.slice(end + 2);
            } else {
                const re = new RegExp("\\r\\n" + m[1] + " [^\\r]*\\r\\n");
                const mm = re.exec(buf);
                if (!mm) break;
                end = mm.index + mm[0].length;
                const raw = buf.slice(0, end);
                replies.push({ code: +m[1], text: raw.slice(4, raw.length - 2), raw, multi: true });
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
        get closed() { return closed; },
        get pending() { return buf; },
        send(s) { conn.write(typeof s === "string" ? bytes(s) : s); },
        async reply(ms = 10000) {
            const t0 = Date.now();
            while (!replies.length) {
                if (closed) return { code: 0, text: "closed", raw: "" };
                let tm;
                await new Promise((res) => { waiter = res; tm = setTimeout(() => { if (waiter === res) { waiter = null; res(); } }, Math.max(1, ms - (Date.now() - t0))); });
                clearTimeout(tm);
                if (!replies.length && Date.now() - t0 >= ms) return { code: -1, text: "timeout", raw: buf };
            }
            return replies.shift();
        },
        async cmd(s, ms) { api.send(s + "\r\n"); return api.reply(ms); },
        async waitClose(ms = 10000) {
            const t0 = Date.now();
            while (!closed && Date.now() - t0 < ms) await new Promise((res) => setTimeout(res, 10));
            return closed;
        },
        close() { if (conn && !closed) conn.close(); },
    };
    return api;
}

export async function login(c, user = "u", pass = "p") {
    await c.ready;
    const g = await c.reply();
    if (g.code !== 220) throw new Error("greeting: " + g.raw);
    const r1 = await c.cmd("USER " + user);
    if (r1.code !== 331) throw new Error("USER: " + r1.raw);
    const r2 = await c.cmd("PASS " + pass);
    if (r2.code !== 230) throw new Error("PASS: " + r2.raw);
}

export function pasvPort(text) {
    const m = /\(\|\|\|(\d+)\|\)/.exec(text);
    if (m) return +m[1];
    const p = /(\d+),(\d+),(\d+),(\d+),(\d+),(\d+)/.exec(text);
    return p ? +p[5] * 256 + +p[6] : 0;
}

export function dataConn(port, host = "127.0.0.1", slow = null, tls = undefined) {
    const chunks = [];
    let since = 0;
    let tm = null;
    let conn = null, closed = false;
    let doneRes;
    const done = new Promise((r) => { doneRes = r; });
    const ready = new Promise((res, rej) => {
        TCPServer.connect({ host, port, connectTimeoutMs: 5000, tls }, {
            connect: (c, err) => { if (!c) rej(new Error("data connect: " + err)); else { conn = c; res(); } },
            data: (c, b) => {
                chunks.push(b);
                if (slow && (since += b.length) >= slow.every) { since = 0; c.pause(); clearTimeout(tm); tm = setTimeout(() => { tm = null; if (!closed) c.resume(); }, slow.ms); }
            },
            close: () => {
                closed = true;
                clearTimeout(tm);
                let n = 0;
                for (const c of chunks) n += c.length;
                const out = new Uint8Array(n);
                let o = 0;
                for (const c of chunks) { out.set(c, o); o += c.length; }
                doneRes(out);
            },
        });
    });
    return { ready, done, send(b) { conn.write(b); }, close() { clearTimeout(tm); if (conn && !closed) conn.close(); }, get closed() { return closed; } };
}

export async function curl(args, opts = {}) {
    const p = new Spawn(CURL, ["-sS", "--max-time", String(opts.secs || 30), ...args], { timeoutMs: (opts.secs || 30) * 1000 + 5000 });
    const out = [], err = [];
    const rd = async (pipe, into) => { for await (const ch of pipe) into.push(ch); };
    await Promise.all([rd(p.stdout, out), rd(p.stderr, err)]);
    const w = await p.wait();
    p.close();
    let n = 0;
    for (const c of out) n += c.length;
    const o = new Uint8Array(n);
    let k = 0;
    for (const c of out) { o.set(c, k); k += c.length; }
    return { code: w.code, out: o, err: err.map((e) => td.decode(e)).join("") };
}

export function sleep(ms) { return new Promise((r) => setTimeout(r, ms)); }

// Shared driver for the dyna:term tty suites: runs a script in a child engine on a real pty (dyna:pty) so term.tty.open() has a controlling
// terminal, reads everything the child writes, and offers expect-style helpers. Every child and pty a case starts is closed by `run`.
import { spawn } from "dyna:pty";
import { args } from "dyna:sys";
import * as file from "dyna:file";
import * as posix from "dyna:posix";

export const BIN = args()[0].startsWith("/") ? args()[0] : String(file.Path.cwd()) + "/" + args()[0];
export const DIR = file.makeTempDir("tty_e2e_").toString();
export const COOKED = { canonical: true, echo: true, signals: true, output: true };
export const RAW = { canonical: false, echo: false, signals: false, output: true };
export const E = "\x1b";
export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
export const alive = (pid) => { try { posix.kill(pid, 0); return true; } catch (e) { return false; } };
export async function gone(pid, ms = 6000) {
    const dl = Date.now() + ms;
    while (alive(pid) && Date.now() < dl) await sleep(10);
    return !alive(pid);
}

export const HEAD = `import { tty, keys } from "dyna:term";
import * as sys from "dyna:sys";
import * as posix from "dyna:posix";
import * as file from "dyna:file";
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const J = (k, v) => console.log("@@" + k + " " + JSON.stringify(v === undefined ? null : v) + "@@");
const errOf = async (f) => { try { await f(); return "none"; } catch (e) { return (e && e.constructor && e.constructor.name) + ":" + (e && e.code || "") + ":" + String(e && e.message || e).slice(0, 80); } };
`;

let seq = 0;
export function script(src) {
    const f = DIR + "/s" + (++seq) + ".js";
    file.writeFile(f, HEAD + src);
    return f;
}

const dec = new TextDecoder();

export async function start(src, o = {}) {
    const f = script(src);
    const flags = o.flags || [];
    const cmd = o.nonLeader ? ["sh", ["-c", "\"$0\" \"$@\"; sleep 6", BIN, ...flags, f]] : o.ulimit ? ["sh", ["-c", "ulimit -n " + o.ulimit + "; exec \"$0\" \"$@\"", BIN, ...flags, f]] : [BIN, [...flags, f]];
    const p = await spawn(cmd[0], { args: cmd[1], cols: o.cols || 100, rows: o.rows || 30, env: o.env, cwd: o.cwd, raw: false });
    const c = { p, out: "", pos: 0, ended: false, waiters: [], reading: false, file: f };
    const wake = () => { const w = c.waiters; c.waiters = []; for (const r of w) r(); };
    c.pump = async () => {
        if (c.reading) return;
        c.reading = true;
        const buf = new Uint8Array(65536);
        for (;;) {
            let n;
            try { n = await p.read(buf); } catch (e) { break; }
            if (n === 0) break;
            c.out += dec.decode(buf.subarray(0, n), { stream: true });
            wake();
        }
        c.ended = true;
        wake();
    };
    if (o.read !== false) c.pump();
    c.until = async (re, ms = 15000) => {
        const dl = Date.now() + ms;
        for (;;) {
            const m = re.exec(c.out.slice(c.pos));
            if (m) { c.pos += m.index + m[0].length; return m; }
            if (c.ended || Date.now() >= dl) throw new Error("timeout waiting for " + re + " (ended=" + c.ended + "), output so far: " + JSON.stringify(c.out.slice(c.pos).slice(-600)));
            await new Promise((r) => { const id = setTimeout(r, Math.min(50, Math.max(1, dl - Date.now()))); c.waiters.push(() => { clearTimeout(id); r(); }); });
        }
    };
    c.json = async (k, ms) => {
        const m = await c.until(new RegExp("@@" + k + " ([^\\n]*?)@@"), ms);
        return JSON.parse(m[1]);
    };
    c.send = (d) => p.write(d);
    c.exit = async (ms = 20000) => {
        let tid;
        const r = await Promise.race([p.wait(), new Promise((res) => { tid = setTimeout(() => res("timeout"), ms); })]);
        clearTimeout(tid);
        if (r === "timeout") throw new Error("child did not exit within " + ms + " ms; output: " + JSON.stringify(c.out.slice(-600)));
        return r;
    };
    c.finish = async () => { try { await p.close(); } catch (e) { void e; } c.ended = true; wake(); };
    return c;
}

export async function run(fn, src, o = {}) {
    const c = await start(src, o);
    try { return await fn(c); } finally { await c.finish(); }
}

export async function modeIs(p, want, ms = 8000) {
    const dl = Date.now() + ms;
    let m = p.mode;
    while (Date.now() < dl) {
        m = p.mode;
        if (m.canonical === want.canonical && m.echo === want.echo && m.signals === want.signals && m.output === want.output) return true;
        await sleep(10);
    }
    return false;
}

export function chunks(bytes, seed, max = 7) {
    let s = seed >>> 0 || 1;
    const rnd = () => { s ^= s << 13; s >>>= 0; s ^= s >>> 17; s ^= s << 5; s >>>= 0; return s; };
    const out = [];
    for (let i = 0; i < bytes.length;) { const n = 1 + (rnd() % max); out.push(bytes.subarray(i, i + n)); i += n; }
    return out;
}

export function cleanup() { file.removeAll(DIR); }

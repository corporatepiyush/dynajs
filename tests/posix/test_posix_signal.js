// flags: --test-hooks
// covers: integration dyna:posix.signal dyna:posix.kill dyna:posix.sleep dyna:posix.now dyna:posix.waitpid dyna:posix.setReadHandler dyna:posix.setWriteHandler -- process-level calls: signals, sleep, child reaping, fd handlers
// Oracles: the kernel's exit status of a child (Exec's code/signal), elapsed monotonic time, and handler side effects.
import { sections as __kitSections } from "../lib/kit.js";
import { makeTempDir, removeAll } from "dyna:file";
const __kitS = __kitSections("test_posix_signal");
import * as P from "dyna:posix";
import { Exec, Spawn, getEnv, pid, platform } from "dyna:sys";
import * as file from "dyna:file";


let n = 0, bad = 0;
function ok(c, what) { n++; if (!c) { bad++; print("FAIL: " + what); } }
function eq(a, b, what) { const x = JSON.stringify(a), y = JSON.stringify(b); ok(x === y, what + " (got " + x + ", want " + y + ")"); }
function thrown(f) { try { f(); return null; } catch (e) { return e; } }
const BIN = getEnv("DYNAJS") || "./dynajs";
const TMPD = makeTempDir("posix_sig_");
const TMP = TMPD.toString() + "/t";
function child(name, src, flags = []) {
    const path = TMP + "_" + name + ".js";
    file.writeFile(path, src);
    return Exec(BIN, [...flags, path], { timeoutMs: 20000 });
}
const within = (p, ms, what) => Promise.race([p, new Promise((_, rej) => setTimeout(() => rej(new Error("timeout: " + what)), ms))]);

await __kitS.section("signal handler runs on the event loop", async () => {
    let hits = 0;
    const got = new Promise((res) => P.signal(P.SIGUSR1, (...a) => { hits++; eq(a.length, 0, "handler gets no arguments"); res(); }));
    P.kill(pid(), P.SIGUSR1);
    await within(got, 5000, "SIGUSR1 handler");
    eq(hits, 1, "one delivery, one call");
    P.signal(P.SIGUSR1, null);
});

await __kitS.section("ignore, default and the kernel's verdict", async () => {
    P.signal(P.SIGUSR2, "ignore");
    P.kill(pid(), P.SIGUSR2);
    ok(P.sleep(30) === true, "an ignored signal does not cut sleep short");
    P.signal(P.SIGUSR2, null);
    const r = child("dflt", `import * as P from "dyna:posix"; import { pid } from "dyna:sys"; P.signal(P.SIGUSR2, "ignore"); P.kill(pid(), P.SIGUSR2); P.signal(P.SIGUSR2, null); P.kill(pid(), P.SIGUSR2); P.sleep(2000); print("survived");`);
    eq([r.code, r.signal], [null, "SIGUSR2"], "null restores the default: the child dies by SIGUSR2 (" + r.stdout + r.stderr + ")");
    const ig = child("ign", `import * as P from "dyna:posix"; import { pid } from "dyna:sys"; P.signal(P.SIGTERM, "ignore"); P.kill(pid(), P.SIGTERM); P.sleep(50); print("survived");`);
    eq([ig.code, String(ig.stdout).trim()], [0, "survived"], "\"ignore\" keeps SIGTERM away");
});

await __kitS.section("signal argument checks", async () => {
    for (const s of [P.SIGKILL, P.SIGSTOP]) {
        const e = thrown(() => P.signal(s, () => {}));
        ok(e instanceof P.PosixError && e.code === "EINVAL" && e.syscall === "signal", "signal(" + s + ") is EINVAL: " + e);
    }
    for (const s of [0, -1, 64, 65, 1.5, NaN, 2 ** 32 + P.SIGUSR1]) ok(thrown(() => P.signal(s, null)) instanceof RangeError, "signal(" + s + ") is a RangeError");
    ok(thrown(() => P.signal(10n, null)) instanceof TypeError, "a bigint signal is a TypeError");
    for (const h of [undefined, "IGNORE", "", 1, {}]) ok(thrown(() => P.signal(P.SIGUSR1, h)) instanceof TypeError, "handler " + JSON.stringify(h) + " is a TypeError");
    const w = child("wk", `import * as file from "dyna:file";
const path = ${JSON.stringify(TMP + "_wsig.js")};
file.writeFile(path, 'import * as P from "dyna:posix"; try { P.signal(P.SIGUSR1, () => {}); Worker.parent.postMessage("no throw"); } catch (e) { Worker.parent.postMessage(e.constructor.name + ": " + e.message); }');
const w = new Worker(path); w.onmessage = (m) => { print(m.data); w.onmessage = null; };`, ["--test-hooks"]);
    ok(/^TypeError/.test(String(w.stdout).trim()), "signal() inside a worker is a TypeError: " + w.stdout + w.stderr);
});

await __kitS.section("kill argument checks and probing", async () => {
    P.kill(pid(), 0);
    ok(true, "kill(self, 0) probes without throwing");
    for (const p of [0, -1]) {
        const e = thrown(() => P.kill(p, 0));
        ok(e instanceof RangeError && /every process/.test(e.message), "kill(" + p + ") is a RangeError: " + e);
    }
    const NSIG = platform() === "linux" ? 65 : 32;
    for (const s of [-1, NSIG, NSIG + 1, 1.5]) ok(thrown(() => P.kill(pid(), s)) instanceof RangeError, "kill sig " + s + " is a RangeError");
    for (const p of [2 ** 31, -(2 ** 31), 2 ** 32 + pid()]) ok(thrown(() => P.kill(p, 0)) instanceof RangeError, "kill pid " + p + " is a RangeError (no wrap)");
    const dead = Exec("/bin/sh", ["-c", "echo $$"]);
    const e = thrown(() => P.kill(Number(String(dead.stdout).trim()), 0));
    ok(e instanceof P.PosixError && e.code === "ESRCH" && e.syscall === "kill", "kill of a reaped pid is ESRCH: " + e);
});

await __kitS.section("sleep", async () => {
    eq(P.sleep(0), true, "sleep(0) returns true");
    let t0 = P.now();
    eq(P.sleep(45.5), true, "fractional sleep completes");
    ok(P.now() - t0 >= 45, "slept at least the asked time: " + (P.now() - t0));
    for (const v of [-1, 2 ** 31, NaN, undefined, Infinity]) ok(thrown(() => P.sleep(v)) instanceof RangeError, "sleep(" + v + ") is a RangeError");
    ok(thrown(() => P.sleep(1n)) instanceof TypeError, "sleep(1n) is a TypeError");
    let fired = 0;
    const got = new Promise((res) => P.signal(P.SIGUSR1, () => { fired++; res(); }));
    const killer = new Spawn("/bin/sh", ["-c", "sleep 0.15; kill -USR1 " + pid()], { stdout: "ignore", stderr: "ignore" });
    t0 = P.now();
    const full = P.sleep(5000);
    const took = P.now() - t0;
    eq(full, false, "a handled signal cuts sleep short and returns false (after " + took.toFixed(0) + " ms)");
    await within(got, 5000, "handler after the cut-short sleep");
    eq(fired, 1, "the handler still runs once");
    await killer.wait();
    P.signal(P.SIGUSR1, null);
    const r = child("intr", `import * as P from "dyna:posix"; P.sleep(30000); print("not interrupted");`, ["--timeout-ms", "300"]);
    ok(r.code === 1 && /interrupted/.test(r.stderr) && !String(r.stdout).includes("not interrupted"), "--timeout-ms interrupts a long sleep through JS (exit 1, not the 113 hard stop): code " + r.code);
    const ro = child("osintr", `import * as posix from "dyna:posix";
posix.sleep(30000); print("not interrupted");`, ["--test-hooks", "--timeout-ms", "300"]);
    ok(ro.code === 1 && !String(ro.stdout).includes("not interrupted"), "--timeout-ms interrupts os.sleep too (exit 1, not 113): code " + ro.code);
});

await __kitS.section("now is the clock of performance.now", async () => {
    const a = P.now(), b = performance.now(), c = P.now();
    ok(a <= b && b <= c, "performance.now lies between two posix.now readings: " + [a, b, c]);
    ok(Math.abs(performance.now() - P.now()) < 50, "os.now is the same clock");
    let mono = true, prev = P.now();
    for (let i = 0; i < 1000; i++) { const t = P.now(); if (t < prev) mono = false; prev = t; }
    ok(mono, "monotonic over 1000 reads");
});

await __kitS.section("waitpid", async () => {
    for (const v of [0, -1, -5, 2 ** 31, 1.5]) ok(thrown(() => P.waitpid(v)) instanceof RangeError, "waitpid(" + v + ") is a RangeError (no wildcard reaping)");
    ok(thrown(() => P.waitpid(1, -1)) instanceof RangeError, "negative flags are a RangeError");
});

await __kitS.section("read and write handlers", async () => {
    const [r, w] = P.pipe();
    const buf = new Uint8Array(8);
    let calls = 0;
    const got = new Promise((res) => P.setReadHandler(r, (...a) => {
        calls++;
        eq(a.length, 0, "read handler gets no arguments");
        const k = P.read(r, buf);
        if (k === 0 || buf[k - 1] === 33) { P.setReadHandler(r, null); res(); }
    }));
    gc();
    P.write(w, "hi!");
    await within(got, 5000, "read handler");
    ok(calls >= 1, "read handler fired after a GC with only the handler holding the callback");
    const wgot = new Promise((res) => P.setWriteHandler(w, () => { P.setWriteHandler(w, null); res("w"); }));
    eq(await within(wgot, 5000, "write handler"), "w", "write handler fires on a writable pipe");
    P.setReadHandler(r, () => { throw new Error("must not run"); });
    P.write(w, "x");
    P.close(r);
    await new Promise((res) => setTimeout(res, 30));
    ok(true, "close() dropped the handler: no call after the fd closed");
    P.close(w);
    ok(thrown(() => P.setReadHandler(r, 5)) instanceof TypeError, "a non-function handler is a TypeError");
    ok(thrown(() => P.setWriteHandler(-1, null)) instanceof RangeError, "fd -1 is a RangeError");
    ok(thrown(() => P.setReadHandler(2 ** 31, null)) instanceof RangeError, "fd 2^31 is a RangeError");
    const keep = child("alive", `import * as P from "dyna:posix"; const [r, w] = P.pipe(); P.setReadHandler(r, () => { P.read(r, new Uint8Array(4)); P.setReadHandler(r, null); print("read"); }); setTimeout(() => P.write(w, "x"), 50);`);
    eq(String(keep.stdout).trim(), "read", "a live read handler keeps the loop running until it is removed");
});

removeAll(TMPD);
print("test_posix_signal: " + n + " checks, " + bad + " failures");
__kitS.end();

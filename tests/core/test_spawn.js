// covers: c:src/modules/sys/sys-spawn.c
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_spawn", { chain: true });
import { Spawn, which } from "dyna:sys";
import * as posix from "dyna:posix";

import { pipeRead, pipeWriter } from "../lib/pipes.js";
let n = 0, fails = 0;
function assert(c, msg) { n++; if (!c) { fails++; print("FAIL: " + msg); } }
function eq(a, b, msg) {
    assert(a === b, msg + " (got " + JSON.stringify(a) + ", want " + JSON.stringify(b) + ")");
}
async function readAll(src) {
    const buf = new Uint8Array(65536);
    let out = "";
    for (;;) {
        const n = await pipeRead(src, buf);
        if (n === 0) break;
        out += new TextDecoder().decode(buf.subarray(0, n));
    }
    return out;
}
function sleepMs(ms) { return new Promise(res => setTimeout(res, ms)); }
// the deadline timer is cleared as soon as the case settles: an uncleared one
// keeps the loop alive for its full length after the case is long done
function withTimeout(p, ms, what) {
    let timer;
    const deadline = new Promise((_, rej) => { timer = setTimeout(() => rej(new Error("TIMEOUT: " + what)), ms); });
    return Promise.race([p, deadline]).finally(() => clearTimeout(timer));
}
async function t(fn, ms) { await withTimeout(fn(), ms, fn.name); }

await __kitS.section("exit 42", async () => {
await t(async function basics() {
    const p = new Spawn("sh", ["-c", "exit 42"]);
    const r = await p.wait();
    eq(r.code, 42, "exit 42 reported through wait()");
    eq(r.signal, null, "and no signal");
    eq(r.timedOut, false, "and timedOut false");
}, 5000);
});

await __kitS.section("echo o1; echo e1 >&2; echo o2; echo e2 >&2", async () => {
await t(async function streams() {
    const p = new Spawn("sh", ["-c", "echo o1; echo e1 >&2; echo o2; echo e2 >&2"]);
    const [o, e, r] = await Promise.all([readAll(p.stdout), readAll(p.stderr), p.wait()]);
    eq(o, "o1\no2\n", "stdout drained in order while stderr is read too");
    eq(e, "e1\ne2\n", "stderr is its own continuous stream");
    eq(r.code, 0, "and the child exited 0");
}, 5000);
});

await __kitS.section("one", async () => {
await t(async function stdin() {
    const p = new Spawn("cat", [], { stdin: "pipe" });
    await pipeWriter(p).write("one ");
    await pipeWriter(p).write("two");
    await pipeWriter(p).ready;
    await pipeWriter(p).close();
    eq(await readAll(p.stdout), "one two", "cat saw the queued bytes, then EOF");
    eq((await p.wait()).code, 0, "and exited 0");
}, 5000);
});

await __kitS.section("$(whoami) `id` a;b a|b a>b *", async () => {
await t(async function noShell() {
    const p = new Spawn("echo", ["$(whoami)", "`id`", "a;b", "a|b", "a>b", "*"]);
    eq(await readAll(p.stdout), "$(whoami) `id` a;b a|b a>b *\n",
       "every metacharacter comes back LITERALLY -- there is no shell");
    await p.wait();
}, 5000);
});

await __kitS.section("a NUL in the command is refused (execve would act on the prefix)", async () => {
await t(async function nulRefusal() {
    let threw = false;
    try { new Spawn("ech\0o", ["hi"]); } catch (e) { threw = true; }
    assert(threw, "a NUL in the command is refused (execve would act on the prefix)");
    threw = false;
    try { new Spawn("echo", ["a\0b"]); } catch (e) { threw = true; }
    assert(threw, "a NUL in an argument is refused");
    threw = false;
    try { new Spawn("echo", [], { env: { "A\0B": "x" } }); } catch (e) { threw = true; }
    assert(threw, "a NUL in an env name is refused");
}, 5000);
});

await __kitS.section("command not found throws (not a bare 127)", async () => {
await t(async function notFound() {
    let threw = false;
    try { new Spawn("definitely-not-a-real-command-xyz"); } catch (e) { threw = true; }
    assert(threw, "command not found throws (not a bare 127)");
}, 5000);
});

await __kitS.section("kill() reports that the child was running", async () => {
await t(async function signals() {
    const p = new Spawn("sleep", ["30"]);
    eq(p.kill("SIGTERM"), true, "kill() reports that the child was running");
    const r = await p.wait();
    eq(r.code, null, "code is null when a signal killed the child (Exec's rule)");
    eq(r.signal, "SIGTERM", "and the signal is named");
    eq(p.kill("SIGTERM"), false, "kill after exit is false");
}, 5000);
});

await __kitS.section("kill by number", async () => {
await t(async function signalNumber() {
    const p = new Spawn("sleep", ["30"]);
    eq(p.kill(9), true, "kill by number");
    eq((await p.wait()).signal, "SIGKILL", "SIGKILL reported");
}, 5000);
});

await __kitS.section("the deadline SIGTERMs the group", async () => {
await t(async function timeoutEscalation() {
    const p = new Spawn("sleep", ["30"], { timeoutMs: 300 });
    const r = await p.wait();
    eq(r.signal, "SIGTERM", "the deadline SIGTERMs the group");
    eq(r.timedOut, true, "and timedOut is set");
}, 8000);
});

await t(async function timeoutGrandchildPipe() {
    if (!which("python3"))
        return;
    const py = "import os,sys,time; os.setsid(); sys.stdout.write(str(os.getpid())+chr(10)); sys.stdout.flush(); time.sleep(60)";
    const cmd = 'python3 -c "' + py + '" & sleep 60';
    const p = new Spawn("sh", ["-c", cmd], { timeoutMs: 700 });
    const buf = new Uint8Array(4096);
    let pid = 0;
    try {
        const n = await withTimeout(pipeRead(p.stdout, buf), 5000, "first read");
        if (n > 0)
            pid = parseInt(new TextDecoder().decode(buf.subarray(0, n))) || 0;
        const parked = pipeRead(p.stdout, buf);
        const w = await withTimeout(p.wait(), 5000, "wait after the deadline");
        eq(w.timedOut, true, "the deadline is reported");
        const got = await withTimeout(parked, 3000, "parked read after a grandchild escaped the kill");
        eq(got, 0, "the parked read settles at EOF (no grandchild hang)");
    } finally {
        if (pid > 0) {
            try { posix.kill(pid, posix.SIGKILL); } catch (e) {}
        }
    }
}, 20000);

await __kitS.section("echo start; sleep 30", async () => {
await t(async function killMidStream() {
    const p = new Spawn("sh", ["-c", "echo start; sleep 30"]);
    const buf = new Uint8Array(4096);
    eq(new TextDecoder().decode(buf.subarray(0, await pipeRead(p.stdout, buf))),
       "start\n", "first chunk arrives");
    const parked = pipeRead(p.stdout, buf);
    await sleepMs(50);
    p.kill("SIGKILL");
    eq(await parked, 0, "the parked read settles at EOF (never hangs)");
    eq((await p.wait()).signal, "SIGKILL", "and the wait reports the kill");
}, 5000);
});

await __kitS.section("cancel() during a parked read settles it", async () => {
await t(async function closeDuringPendingRead() {
    const p = new Spawn("sleep", ["1"]);
    const buf = new Uint8Array(4096);
    const reader = p.stdout.getReader();
    const parked = reader.read();
    await sleepMs(30);
    await reader.cancel();
    assert((await parked).done, "cancel() during a parked read settles it done");
    await p.wait();
}, 8000);
});

await __kitS.section("close() settles a parked wait with the kill it delivered", async () => {
await t(async function closeDuringPendingWait() {
    const p = new Spawn("sleep", ["1"]);
    const w = p.wait();
    w.catch(() => {});
    await sleepMs(30);
    p.close();
    const r = await w;
    eq(r.signal, "SIGKILL", "close() settles a parked wait with the kill it delivered");
    eq(p.closed, true, "and the object reports closed");
}, 8000);
});

await __kitS.section("dd if=/dev/zero bs=65536 count=8192 2>/dev/null", async () => {
await t(async function backpressure() {
    const p = new Spawn("sh", ["-c", "dd if=/dev/zero bs=65536 count=8192 2>/dev/null"]);
    const buf = new Uint8Array(1 << 20);
    let total = 0;
    while (total < 32 * 1024 * 1024) {
        const got = await pipeRead(p.stdout, buf);
        if (got === 0) break;
        total += got;
    }
    await sleepMs(300);
    while (total < 64 * 1024 * 1024) {
        const got = await pipeRead(p.stdout, buf);
        if (got === 0) break;
        total += got;
    }
    assert(total >= 64 * 1024 * 1024,
           "backpressure stalled the child, then the transfer resumed (got " + total + ")");
    p.kill("SIGKILL");
    await p.wait();
}, 30000);
});

await __kitS.section("pwd; echo $FOO", async () => {
await t(async function cwdAndEnv() {
    const p = new Spawn("sh", ["-c", "pwd; echo $FOO"], { cwd: "/tmp", env: { FOO: "bar" } });
    const out = (await readAll(p.stdout)).replace("/private/tmp", "/tmp");
    eq(out, "/tmp\nbar\n", "cwd and env are applied");
    await p.wait();
}, 5000);
});

await __kitS.section("a second reader on one pipe is refused", async () => {
await t(async function concurrencyRefusals() {
    const p = new Spawn("sleep", ["1"]);
    const buf = new Uint8Array(4096);
    const r1 = p.stdout.getReader();
    r1.read().catch(() => {});
    let threw = false;
    try { p.stdout.getReader(); } catch (e) { threw = e instanceof TypeError; }
    assert(threw, "a second reader on one pipe is refused");
    await r1.cancel();
    const w1 = p.wait();
    w1.catch(() => {});
    threw = false;
    try { p.wait(); } catch (e) { threw = true; }
    assert(threw, "a second concurrent wait() is refused");
    p.close();
    const r = await w1;
    eq(r.signal, "SIGKILL", "the parked wait still settles (with the kill)");
}, 8000);
});

await __kitS.section("exit 7", async () => {
await t(async function waitReplays() {
    const p = new Spawn("sh", ["-c", "exit 7"]);
    await p.wait();
    eq((await p.wait()).code, 7, "wait() after exit replays the recorded result");
}, 5000);
});

await __kitS.section("a stdio view pulled into a local outlives the dropped Spawn", async () => {
await t(async function viewOutlivesSpawn() {
    let out;
    {
        const p = new Spawn("echo", ["survivor"]);
        out = p.stdout;
        await p.wait();
    }
    await sleepMs(100);
    eq(await readAll(out), "survivor\n",
       "a stdio view pulled into a local outlives the dropped Spawn");
}, 5000);
});

await __kitS.section("close() on a parked wait() is prompt, before the 6 s sleep ends", async () => {
await t(async function closeParkedWaitIsPromptAndReal() {
    const p = new Spawn("sleep", ["6"]);
    const w = p.wait();
    w.catch(() => {});
    await sleepMs(100);
    const t0 = Date.now();
    p.close();
    const dt = Date.now() - t0;
    // wall-clock: a deadline/timeout check; the bound sits far above the deadline and below the hang it guards against, so load only narrows the gap
    assert(dt < 5000, "close() on a parked wait() is prompt, before the 6 s sleep ends (got " + dt + " ms -- a blocking close waited for natural death)");
    const r = await w;
    eq(r.signal, "SIGKILL", "the parked wait settles with the REAL SIGKILL close() delivered");
}, 8000);
});

await __kitS.section("sleep 30", async () => {
await t(async function closeWithLiveViewsKills() {
    const p = new Spawn("sh", ["-c", "sleep 30"]);
    const buf = new Uint8Array(1024);
    const r1 = pipeRead(p.stdout, buf);
    r1.catch(() => {});
    await sleepMs(50);
    const pid = p.pid;
    p.close();
    eq(p.closed, true, "closed with live views");
    eq(p.pid, -1, "pid reads -1 after close");
    let threw = false;
    try { await pipeRead(p.stdout, buf); } catch (e) { threw = /closed/.test(e.message); }
    assert(threw, "view access after close throws 'the process is closed'");
    threw = false;
    try { p.kill("SIGKILL"); } catch (e) { threw = true; }
    assert(threw, "kill after close throws (nothing left to kill)");
    const chk = new Spawn("sh", ["-c",
        "sleep 0.3; if kill -0 " + pid + " 2>/dev/null; then echo alive; else echo gone; fi"]);
    const alive = await readAll(chk.stdout);
    await chk.wait();
    eq(alive.trim(), "gone", "the closed child's pid is gone");
}, 10000);
});

await t(async function concurrentAwaitedReads() {
    const jobs = new Array(12).fill(0).map((_, i) => async () => {
        const p = new Spawn("sh", ["-c", "echo c-" + i + "; sleep 0.05"]);
        const o = await readAll(p.stdout);
        const r = await p.wait();
        return o.trim() + "/" + r.code;
    });
    const outs = await withTimeout(Promise.all(jobs.map(f => f())), 15000, "concurrent reads");
    for (let i = 0; i < 12; i++) {
        eq(outs[i], "c-" + i + "/0", "concurrent job " + i + " result");
    }
}, 20000);

await t(async function spawnChurnMixedModes() {
    for (let i = 0; i < 40; i++) {
        const mode = i % 4;
        const p = new Spawn("sleep", ["30"]);
        if (mode === 0) {
            p.close();
        } else if (mode === 1) {
            const b = new Uint8Array(1024);
            const r = pipeRead(p.stdout, b);
            r.catch(() => {});
            p.close();
            try { await r; } catch (e) {}
        } else if (mode === 2) {
            p.kill("SIGKILL");
            await p.wait();
            p.close();
        } else {
            const pi = new Spawn("cat", [], { stdin: "pipe" });
            await pipeWriter(pi).write("x");
            const f = pipeWriter(pi).ready;
            pi.close();
            try { await f; } catch (e) {}
        }
        n++;
    }
}, 30000);

await __kitS.section("spawn", async () => {
await t(async function noZombies() {
    const pids = [];
    for (let i = 0; i < 100; i++) {
        const p = new Spawn("true");
        const r = await p.wait();
        if (r.code !== 0) { fails++; print("FAIL: spawn " + i + " nonzero"); break; }
        pids.push(p.pid);
        n++;
    }
    await sleepMs(600);
    const ps = new Spawn("/bin/sh", ["-c",
        "for p in " + pids.join(" ") + "; do ps -p $p -o stat= 2>/dev/null | grep -q Z && echo $p; done; true"]);
    const z = (await readAll(ps.stdout)).trim();
    await ps.wait();
    eq(z, "", "no zombie left among the 100 spawned pids");
}, 60000);
});
await __kitS.section("stdin backpressure", async () => {
    const a = new Spawn("head", ["-c", "3000000", "/dev/zero"]);
    const b = new Spawn("sh", ["-c", "sleep 0.2; wc -c"], { stdin: "pipe", maxPipe: 65536 });
    const out = readAll(b.stdout);
    await a.stdout.pipeTo(b.stdin);
    eq(Number((await out).trim()), 3000000, "pipeTo into a slow child passes more than maxPipe");
    await a.wait();
    await b.wait();
    a.close();
    b.close();
});
__kitS.end();

print("test_spawn: " + (n - fails) + "/" + n + " assertions, " + fails + " failures");
if (fails > 0) throw new Error("test_spawn failed");

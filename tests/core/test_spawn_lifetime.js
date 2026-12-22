// flags: --test-hooks
// covers: c:src/modules/sys/sys-spawn.c
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_spawn_lifetime");
import { Spawn } from "dyna:sys";


import { pipeRead, pipeWriter } from "../lib/pipes.js";
let n = 0, fails = 0;
function eq(a, b, m) {
    n++;
    if (!Object.is(a, b)) { fails++; print("FAIL: " + m + " (got " + a + ", want " + b + ")"); }
}
function ok(c, m) { n++; if (!c) { fails++; print("FAIL: " + m); } }
function assert(c, m) { n++; if (!c) { fails++; throw new Error("assert: " + m); } }
const sleepMs = (ms) => new Promise((r) => setTimeout(r, ms));
function withTimeout(p, ms, what) {
    return new Promise((res, rej) => {
        const to = setTimeout(() => rej(new Error("timeout: " + what)), ms);
        p.then((v) => { clearTimeout(to); res(v); }, (e) => { clearTimeout(to); rej(e); });
    });
}
async function readAll(src) {
    const chunks = [];
    for (;;) {
        const b = new Uint8Array(4096);
        const k = await pipeRead(src, b);
        if (k === 0) break;
        chunks.push(b.subarray(0, k));
    }
    let total = 0;
    for (const c of chunks) total += c.length;
    const out = new Uint8Array(total);
    let o = 0;
    for (const c of chunks) { out.set(c, o); o += c.length; }
    return new TextDecoder().decode(out);
}
function collect() { gc(); }

await __kitS.section("sleep 0.15; exit", async () => {
await (async function droppedSpawnParkedWaitStillSettles() {
    const jobs = [];
    for (let i = 0; i < 8; i++) {
        let p = new Spawn("sh", ["-c", "sleep 0.15; exit " + i]);
        const w = p.wait();
        p = null;
        jobs.push(w);
    }
    collect();
    const rs = await withTimeout(Promise.all(jobs), 15000, "dropped awaited waits");
    for (let i = 0; i < 8; i++) eq(rs[i].code, i, "dropped spawn's wait() settled with the real code " + i);
})();
});

await __kitS.section("sleep 0.1; echo r-", async () => {
await (async function droppedSpawnParkedReadStillSettles() {
    const jobs = [];
    for (let i = 0; i < 8; i++) {
        let p = new Spawn("sh", ["-c", "sleep 0.1; echo r-" + i]);
        const r = readAll(p.stdout);
        p = null;
        jobs.push(r);
    }
    collect();
    const outs = await withTimeout(Promise.all(jobs), 15000, "dropped awaited reads");
    for (let i = 0; i < 8; i++) eq(outs[i].trim(), "r-" + i, "dropped spawn's read() delivered " + i);
})();
});

await __kitS.section("echo via-view", async () => {
await (async function viewHeldAfterObjectDropped() {
    let p = new Spawn("sh", ["-c", "echo via-view"]);
    const view = p.stdout;
    p = null;
    collect();
    const out = await withTimeout(readAll(view), 10000, "view read");
    eq(out.trim(), "via-view", "a stdio view alone keeps the pipe readable");
})();
});

await (async function thirtyTwoConcurrentDroppedReads() {
    const jobs = Array.from({ length: 32 }, (_, i) => (async () => {
        let p = new Spawn("sh", ["-c", "printf 'j-" + i + "x'"]);
        const o = await readAll(p.stdout);
        const w = p.wait();
        p = null;
        const r = await w;
        return o.trim() + "/" + r.code;
    })());
    collect();
    const outs = await withTimeout(Promise.all(jobs), 25000, "32 dropped reads");
    for (let i = 0; i < 32; i++) eq(outs[i], "j-" + i + "x/0", "32-job result " + i);
})();

await __kitS.section("trap '' TERM; sleep 30", async () => {
await (async function closeIsPromptWithParkedWaitAndViews() {
    const p = new Spawn("sh", ["-c", "trap '' TERM; sleep 30"]);
    const buf = new Uint8Array(64);
    const r = pipeRead(p.stdout, buf);
    r.catch(() => {});
    const w = p.wait();
    w.catch(() => {});
    await sleepMs(60);
    const t0 = Date.now();
    p.close();
    const dt = Date.now() - t0;
    // wall-clock: a deadline/timeout check; the bound sits far above the deadline and below the hang it guards against, so load only narrows the gap
    ok(dt < 5000, "close() with a parked wait is prompt (got " + dt + " ms)");
    const res = await withTimeout(w, 5000, "wait settles on close");
    eq(res.signal, "SIGKILL", "parked wait() reports the SIGKILL close() delivered");
    let threw = false;
    try { await r; } catch (e) { threw = /close/.test(e.message); }
    ok(threw, "the parked read rejects on close()");
})();
});

await __kitS.section("for p in", async () => {
await (async function noZombieAmongOurPidsAfterChurn() {
    const pids = [];
    for (let i = 0; i < 120; i++) {
        const p = new Spawn("true");
        pids.push(p.pid);
        p.close();
    }
    await sleepMs(400);
    const chk = new Spawn("/bin/sh", ["-c",
        "for p in " + pids.join(" ") + "; do ps -p $p -o stat= 2>/dev/null | grep -q Z && echo $p; done; true"]);
    const z = (await readAll(chk.stdout)).trim();
    await chk.wait();
    eq(z, "", "no zombie among the 120 closed pids");
    eq(pids.length, 120, "all 120 spawns got a pid");
})();
});

await __kitS.section("echo x", async () => {
await (async function fdBudgetSurvivesChurn() {
    for (let i = 0; i < 60; i++) {
        const p = new Spawn("sh", ["-c", "echo x"]);
        const out = await readAll(p.stdout);
        eq(out.trim(), "x", "churn read " + i);
        await p.wait();
    }
})();
});

await __kitS.section("write settles", async () => {
await (async function stdinFlushSurvivesDroppedObject() {
    let p = new Spawn("cat", [], { stdin: "pipe" });
    const w = pipeWriter(p).write("hello");
    const wr = pipeWriter(p);
    const f = wr.ready;
    const o = readAll(p.stdout);
    p = null;
    collect();
    eq(await withTimeout(w, 5000, "write settles"), undefined, "the write settles");
    await withTimeout(f, 5000, "flush settles");
    wr.close();
    eq((await withTimeout(o, 10000, "cat echoes")).trim(), "hello", "the child received the bytes");
})();
});
__kitS.end();

print("test_spawn_lifetime: " + (n - fails) + "/" + n + " assertions, " + fails + " failures");
if (fails > 0) throw new Error("test_spawn_lifetime failed");

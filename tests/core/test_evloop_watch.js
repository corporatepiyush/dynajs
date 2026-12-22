// covers: c:src/modules/libc/libc-os.c
// From 16 live posix.setReadHandler/posix.setWriteHandler fds the loop keeps them in
// one kqueue/epoll set and puts only that set's fd into poll(), so a wake-up no
// longer costs O(registered fds); it drops back to plain poll() below 8. What
// poll() gave for free and the set must reproduce:
//   - level-triggered readiness, read and write, EOF/hang-up reaches the read
//     handler, one callback per handler per wake (read preferred);
//   - a handler whose fd was closed is dropped, so it cannot keep the loop
//     alive: posix.close drops it at once, any other close within a second;
//   - fds the set refuses (regular files under epoll) still work;
//   - moving across the thresholds in both directions loses nothing.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_evloop_watch");
import { exec } from "dyna:sys";
import * as file from "dyna:file";
import { removeQuiet } from "../lib/sysio.js";
import * as posix from "dyna:posix";
import * as sys from "dyna:sys";

let n = 0, fails = 0;
function ok(c, m, extra) { n++; if (!c) { fails++; print("FAIL: " + m + (extra !== undefined ? " -- " + extra : "")); } }
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const until = async (pred, ms) => { const t0 = Date.now(); while (!pred() && Date.now() - t0 < ms) await sleep(2); return pred(); };

function pipes(k) { const a = []; for (let i = 0; i < k; i++) { const p = posix.pipe(); a.push({ r: p[0], w: p[1] }); } return a; }
function closeAll(ps) { for (const p of ps) { posix.setReadHandler(p.r, null); posix.setWriteHandler(p.w, null); posix.close(p.r); posix.close(p.w); } }
const one = new Uint8Array(1);
const drain = (fd) => { const b = new Uint8Array(64); return posix.read(fd, b.buffer, 0, 64); };

// 1. readiness through the set: exactly the written pipes fire, every round
async function readRounds(count, label) {
    const ps = pipes(count);
    const fired = new Array(count).fill(0);
    ps.forEach((p, i) => posix.setReadHandler(p.r, () => { fired[i]++; drain(p.r); }));
    let good = true;
    for (let round = 0; round < 6; round++) {
        const pick = [];
        for (let i = round % 3; i < count; i += 3 + round) pick.push(i);
        fired.fill(0);
        for (const i of pick) posix.write(ps[i].w, one.buffer, 0, 1);
        await until(() => pick.every((i) => fired[i] > 0), 2000);
        await sleep(5);
        const extra = fired.findIndex((f, i) => f && !pick.includes(i));
        if (!pick.every((i) => fired[i] === 1) || extra >= 0) { good = false; print("  round " + round + " fired " + fired.join("")); break; }
    }
    ok(good, label + ": exactly the written pipes fire, once each");
    const watched = sys.loopStats().watched;
    ok(count >= 16 ? watched === count : watched === 0, label + ": " + (count >= 16 ? "every handler is in the set" : "the set is not used"), watched);
    closeAll(ps);
}
await readRounds(4, "4 handlers (poll path)");
await readRounds(40, "40 handlers (watch set)");
await readRounds(300, "300 handlers (watch set, more ready than one batch)");

// 2. level-triggered: data left unread fires again
await __kitS.section("2. level-triggered: data left unread fires again", async () => {
    const ps = pipes(20);
    let hits = 0;
    posix.setReadHandler(ps[7].r, () => { if (++hits === 3) drain(ps[7].r); });
    for (const p of ps) if (p !== ps[7]) posix.setReadHandler(p.r, () => {});
    posix.write(ps[7].w, one.buffer, 0, 1);
    await until(() => hits >= 3, 2000);
    await sleep(20);
    ok(hits === 3, "unread data fires again until it is read", hits);
    closeAll(ps);
});

// 3. write handlers and hang-up
await __kitS.section("3. write handlers and hang-up", async () => {
    const ps = pipes(20);
    const w = new Array(20).fill(0);
    ps.forEach((p, i) => posix.setWriteHandler(p.w, () => { w[i]++; posix.setWriteHandler(p.w, null); }));
    ok(await until(() => w.every((x) => x === 1), 2000), "every writable pipe's write handler fires once", w.join(""));
    let eof = -1;
    ps.forEach((p) => posix.setReadHandler(p.r, () => {}));
    posix.setReadHandler(ps[3].r, () => { eof = drain(ps[3].r); posix.setReadHandler(ps[3].r, null); });
    posix.close(ps[3].w);
    ps[3].w = posix.pipe()[1];
    ok(await until(() => eof === 0, 2000), "closing the write end reaches the read handler as EOF", eof);
    closeAll(ps);
});

// 4. read preferred, one callback per handler per wake, with both armed
await __kitS.section("4. read preferred, one callback per handler per wake, with both armed", async () => {
    const ps = pipes(20);
    for (const p of ps) posix.setReadHandler(p.r, () => {});
    const order = [];
    posix.setReadHandler(ps[0].r, () => { order.push("r"); drain(ps[0].r); });
    posix.write(ps[0].w, one.buffer, 0, 1);
    posix.setWriteHandler(ps[0].w, () => { order.push("w"); posix.setWriteHandler(ps[0].w, null); });
    await until(() => order.length >= 2, 2000);
    ok(order.length === 2 && order.includes("r") && order.includes("w"), "a read handler and a write handler on one pipe both run", order.join(""));
    closeAll(ps);
});

// 4b. a handler cleared while its fd stays open is out of the set: data that
//     arrives afterwards calls nothing (a stale registration would hand the
//     loop a freed handler)
await __kitS.section("4b. a handler cleared while its fd stays open is out of the set: data that arrives", async () => {
    const ps = pipes(24);
    let stale = 0, live = 0;
    ps.forEach((p, i) => posix.setReadHandler(p.r, i < 12 ? () => { stale++; } : () => { live++; drain(p.r); }));
    await sleep(5);
    for (let i = 0; i < 12; i++) posix.setReadHandler(ps[i].r, null);
    for (let i = 0; i < 24; i++) posix.write(ps[i].w, one.buffer, 0, 1);
    await until(() => live >= 12, 2000);
    await sleep(20);
    ok(stale === 0 && live === 12, "cleared handlers stay silent, live ones fire", stale + "/" + live);
    closeAll(ps);
});

// 5. a regular file among them (epoll refuses it; poll() calls it readable)
await __kitS.section("5. a regular file among them (epoll refuses it; poll() calls it readable)", async () => {
    const path = (sys.getEnv("TMPDIR") || "/tmp") + "/dj_evloop_watch_" + sys.pid();
    file.writeFile(path, "x");
    const fd = posix.open(path, posix.O_RDONLY);
    const ps = pipes(20);
    for (const p of ps) posix.setReadHandler(p.r, () => {});
    let hit = 0;
    posix.setReadHandler(fd, () => { hit++; posix.setReadHandler(fd, null); });
    ok(await until(() => hit === 1, 2000), "a regular-file fd in the set still fires");
    posix.close(fd); removeQuiet(path);
    closeAll(ps);
});

// 5b. one fd readable AND writable (a regular file opened read-write): like
//     poll(), each wake runs one callback for it and the read handler wins;
//     the write handler runs once the read handler is gone
await __kitS.section("5b. one fd readable AND writable (a regular file opened read-write): like poll()", async () => {
    const path = (sys.getEnv("TMPDIR") || "/tmp") + "/dj_evloop_watch_rw_" + sys.pid();
    file.writeFile(path, "abc");
    const fd = posix.open(path, posix.O_RDWR);
    const ps = pipes(20);
    for (const p of ps) posix.setReadHandler(p.r, () => {});
    const order = [];
    posix.setReadHandler(fd, () => { order.push("r"); if (order.length === 5) posix.setReadHandler(fd, null); });
    posix.setWriteHandler(fd, () => { order.push("w"); posix.setWriteHandler(fd, null); });
    await until(() => order.length >= 6, 2000);
    ok(order.join("") === "rrrrrw", "read wins while both are ready, then write runs", order.join(""));
    posix.close(fd); removeQuiet(path);
    closeAll(ps);
});

// 6. thresholds both ways: grow 4 -> 40, shrink to 2, grow again
await __kitS.section("6. thresholds both ways: grow 4 -> 40, shrink to 2, grow again", async () => {
    const ps = pipes(40);
    const fired = new Array(40).fill(0);
    const arm = (i) => posix.setReadHandler(ps[i].r, () => { fired[i]++; drain(ps[i].r); });
    let good = true, prevWatched = false;
    for (const live of [4, 40, 12, 2, 30]) {
        for (let i = 0; i < 40; i++) if (i < live) arm(i); else posix.setReadHandler(ps[i].r, null);
        fired.fill(0);
        for (let i = 0; i < live; i++) posix.write(ps[i].w, one.buffer, 0, 1);
        if (!await until(() => fired.slice(0, live).every((x) => x === 1), 2000)) { good = false; print("  at " + live + ": " + fired.join("")); }
        const want = live >= 16 || (live >= 8 && prevWatched) ? live : 0;
        const got = sys.loopStats().watched;
        if (got !== want) { good = false; print("  at " + live + ": watched " + got + ", want " + want); }
        prevWatched = got > 0;
    }
    ok(good, "nothing is lost while crossing the thresholds");
    closeAll(ps);
});

// 7. the loop stays idle: 64 quiet handlers, a 300 ms timer
await __kitS.section("7. the loop stays idle: 64 quiet handlers, a 300 ms timer", async () => {
    const ps = pipes(64);
    for (const p of ps) posix.setReadHandler(p.r, () => {});
    await sleep(10);
    const w0 = sys.loopStats().waits;
    await sleep(300);
    const waits = sys.loopStats().waits - w0;
    ok(waits <= 3, "64 quiet handlers do not wake the loop", waits);
    closeAll(ps);
});

// 8. a closed fd cannot keep the loop alive. The child sets 20 handlers, then
//    has a Worker close ten fds behind the loop's back (a close on another thread drops only that thread's handlers) and
//    clears the rest; it must exit by itself.
function child(src) {
    const path = (sys.getEnv("TMPDIR") || "/tmp") + "/dj_evloop_watch_child_" + sys.pid() + ".js";
    file.writeFile(path, src);
    const t0 = Date.now();
    const r = exec(sys.getEnv("DJ_BIN") || "./dynajs", [path], { stdin: "inherit", stdout: "inherit", stderr: "inherit", timeoutMs: 8000 });
    const st = r.timedOut ? null : r.code === 0 ? 0 : (r.code ?? r.signal);
    removeQuiet(path);
    removeQuiet(path + ".closer.js");
    return { st, ms: Date.now() - t0 };
}
function childBest(src, limitMs) {
    let best = null;
    for (let i = 0; i < 3; i++) {
        const r = child(src);
        if (r.st !== 0) return r;
        if (best === null || r.ms < best.ms) best = r;
        if (best.ms < limitMs) break;
    }
    return best;
}
const childHead = `import * as posix from "dyna:posix";
const ps = []; for (let i = 0; i < 20; i++) ps.push(posix.pipe());
for (const p of ps) posix.setReadHandler(p[0], () => {});
`;
__kitS.section("setTimeout", () => {
    // ten closed behind the loop's back keep it above the leave threshold, so
    // only the set's own sweep can find them
    const r = childBest(childHead + `import * as file from "dyna:file";
const closer = scriptArgs[0] + ".closer.js";
file.writeFile(closer, 'import * as posix from "dyna:posix"; Worker.parent.onmessage = (e) => { for (const fd of e.data) posix.close(fd); Worker.parent.postMessage(1); Worker.parent.onmessage = null; };');
setTimeout(() => {
    const w = new Worker(closer);
    w.onmessage = () => { w.onmessage = null; for (let i = 10; i < 20; i++) posix.setReadHandler(ps[i][0], null); };
    w.postMessage(ps.slice(0, 10).map((p) => p[0]));
}, 20);\n`, 4000);
    ok(r.st === 0 && r.ms < 4000, "handlers whose fds were closed elsewhere are reaped (child exited)", JSON.stringify(r));
});
__kitS.section("setTimeout(() => { for (let i = 0; i < 20; i++) posix.close(ps[i][0]); }, 20)", () => {
    const r = childBest(childHead + `setTimeout(() => { for (let i = 0; i < 20; i++) posix.close(ps[i][0]); }, 20);\n`, 1500);
    ok(r.st === 0 && r.ms < 1500, "posix.close drops its handler at once (child exited)", JSON.stringify(r));
});
__kitS.end();

print("test_evloop_watch: " + n + " checks, " + fails + " failures");
if (fails) throw new Error(fails + " failures");

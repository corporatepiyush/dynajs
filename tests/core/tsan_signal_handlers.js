// Runs the native signal handlers under a ThreadSanitizer engine (tests/ctest/run.sh tsan-workers): races on handler state,
// and on Linux TSan any async-signal-unsafe call inside a handler (report_signal_unsafe stays on; macOS TSan reports
// neither malloc nor errno spoiling in a handler, measured with a plain C control, so there it checks races only). Covered:
// js_px_signal_handler (posix.signal SIGUSR1/SIGUSR2 raised 64 times from this process while I/O pool work runs) and
// dyn_childreg_on_signal (a child engine holding a registered grandchild gets SIGTERM; its TSan stderr must stay clean).
// On an ordinary build it only checks the handlers fire and the child dies by SIGTERM. Not covered: dyn_raw_on_signal
// (needs a TTY in raw mode).
import * as posix from "dyna:posix";
import * as sys from "dyna:sys";
import * as file from "dyna:file";

import { pipeRead } from "../lib/pipes.js";
if (scriptArgs[1] === "--child") {
    const g = new sys.Spawn("/bin/sleep", ["30"], { stdin: "ignore" });
    print("ready " + g.pid);
    await new Promise(() => { setTimeout(() => {}, 30000); });
} else {
    const ROUNDS = 64;
    let usr1 = 0, usr2 = 0, done;
    const all = new Promise((r) => { done = r; });
    const tick = () => { if (usr1 + usr2 === ROUNDS) done(); };
    posix.signal(posix.SIGUSR1, () => { usr1++; tick(); });
    posix.signal(posix.SIGUSR2, () => { usr2++; tick(); });
    const T = String(file.tempDir()).replace(/\/+$/, "") + "/tsan_sig_" + sys.pid();
    for (let i = 0; i < ROUNDS; i++) {
        void file.async.writeFile(T + "." + (i & 7), "x".repeat(4096)).catch(() => {});
        posix.kill(sys.pid(), i & 1 ? posix.SIGUSR2 : posix.SIGUSR1);
        await new Promise((r) => setTimeout(r, 0));
    }
    let timer;
    const ok = await Promise.race([all.then(() => true), new Promise((r) => { timer = setTimeout(() => r(false), 10000); })]);
    clearTimeout(timer);
    posix.signal(posix.SIGUSR1, null);
    posix.signal(posix.SIGUSR2, null);
    for (let i = 0; i < 8; i++) { try { file.remove(T + "." + i); } catch (e) { void e; } }
    if (!ok) throw new Error(`signal handlers fired ${usr1}+${usr2} of ${ROUNDS}`);

    const c = new sys.Spawn(sys.args()[0], [scriptArgs[0], "--child"], { stdin: "ignore" });
    const dec = new TextDecoder(), buf = new Uint8Array(256);
    let out = "";
    while (!/ready \d+/.test(out)) {
        const n = await pipeRead(c.stdout, buf);
        if (n <= 0) break;
        out += dec.decode(buf.subarray(0, n));
    }
    if (!/ready \d+/.test(out)) throw new Error("child never got ready: " + JSON.stringify(out));
    posix.kill(c.pid, posix.SIGTERM);
    const res = await c.wait();
    let err = "";
    for (;;) { const n = await pipeRead(c.stderr, buf); if (n <= 0) break; err += dec.decode(buf.subarray(0, n)); }
    c.close();
    if (/ThreadSanitizer/.test(err)) { print(err); throw new Error("child TSan report inside dyn_childreg_on_signal"); }
    if (res.signal !== 15 && res.signal !== "SIGTERM") throw new Error("child did not die by SIGTERM: " + JSON.stringify(res));
    print(`tsan_signal_handlers: ok (${usr1} SIGUSR1 + ${usr2} SIGUSR2 handled; child SIGTERM clean)`);
}

// covers: dyna:posix.waitpid
// posix.waitpid on raw children that no Exec/Spawn owns (replaces the os.exec-based legacy split, P-POSIX phase C): /bin/sh starts
// `sh -c "exit 7"` and `sleep 5` in the background, then execs this engine on the same pid, so both are direct children of the child
// engine that nothing in it registered. Oracles: the shell's own exit status and signal semantics, ECHILD from the kernel.
import { sections as __kitSections } from "../lib/kit.js";
import * as P from "dyna:posix";
import { Exec, args } from "dyna:sys";

const SELF = scriptArgs[0];

if (scriptArgs[1] === "--child") {
    const p1 = Number(scriptArgs[2]), p2 = Number(scriptArgs[3]);
    const out = {};
    const w1 = P.waitpid(p1);
    out.w1 = [w1.pid === p1, w1.code, w1.signal];
    const w2 = P.waitpid(p2, P.WNOHANG);
    out.w2 = [w2.pid, w2.code, w2.signal];
    P.kill(p2, P.SIGKILL);
    const w3 = P.waitpid(p2);
    out.w3 = [w3.pid === p2, w3.code, w3.signal === P.SIGKILL || w3.signal === "SIGKILL"];
    try { P.waitpid(p2); out.e = "no throw"; } catch (e) { out.e = [e instanceof P.PosixError, e.code, e.syscall]; }
    try { P.waitpid(p1, P.WNOHANG); out.e1 = "no throw"; } catch (e) { out.e1 = e.code; }
    print("RESULT " + JSON.stringify(out));
} else {
    const __kitS = __kitSections("test_posix_waitpid_raw");
    let n = 0, bad = 0;
    const ok = (c, what) => { n++; if (!c) { bad++; print("FAIL: " + what); } };
    const eq = (a, b, what) => { const x = JSON.stringify(a), y = JSON.stringify(b); ok(x === y, what + " (got " + x + ", want " + y + ")"); };
    await __kitS.section("waitpid on raw children", async () => {
        const sh = 'sh -c "exit 7" </dev/null >/dev/null 2>&1 & p1=$!; /bin/sleep 5 </dev/null >/dev/null 2>&1 & p2=$!; exec "$0" "$1" --child "$p1" "$p2"';
        const r = Exec("/bin/sh", ["-c", sh, args()[0], SELF], { timeoutMs: 20000 });
        eq([r.code, r.timedOut], [0, false], "child engine exits 0: " + String(r.stderr).slice(-300));
        const line = String(r.stdout).split("\n").find((l) => l.startsWith("RESULT "));
        ok(!!line, "child printed its results: " + String(r.stdout).slice(-300));
        const o = line ? JSON.parse(line.slice(7)) : {};
        eq(o.w1, [true, 7, null], "waitpid reaps the exited child with its exit code");
        eq(o.w2, [0, null, null], "WNOHANG on a running child gives pid 0");
        eq(o.w3, [true, null, true], "a killed child reports SIGKILL and no code");
        eq(o.e, [true, "ECHILD", "waitpid"], "a reaped pid is a PosixError ECHILD from waitpid");
        eq(o.e1, "ECHILD", "the first child is gone too");
    });
    print("test_posix_waitpid_raw: " + n + " checks, " + bad + " failures");
    __kitS.end();
}

// covers: dyna:sys.Exec
// F-EXEC-TIMEOUT-NOPIPE: timeoutMs holds whatever the stdio. With stdout/stderr "inherit", "ignore" or an fd there is no pipe to poll,
// and a child that closes its pipes early leaves the pump loop at once; both used to block in waitpid past the deadline (sleep 3 ran
// 3.02 s, timedOut false). Now the wait after the pipes is bounded by the deadline (kqueue EVFILT_PROC / pidfd, else 20 ms slices):
// SIGTERM at the deadline, SIGKILL after the 2 s grace, timedOut true. An engine interrupt during the wait (CLI --timeout-ms) SIGKILLs
// the group and throws. Wall-clock bounds are upper bounds with seconds of slack: the old code needs the full 6 s sleep.
// Rule 18: timeoutMs 0/1/-1/2^53/NaN/Infinity, a valueOf object, a throwing getter, a Proxy options bag.
import { sections as __kitSections } from "../lib/kit.js";
import { makeTempDir, removeAll } from "dyna:file";
import * as file from "dyna:file";
import { Exec, args } from "dyna:sys";
import * as P from "dyna:posix";

const __kitS = __kitSections("test_sys_exec_timeout_stdio");
const BIN = args()[0];
let n = 0, bad = 0;
function ok(c, what) { n++; if (!c) { bad++; print("FAIL: " + what); } }
function thrown(f) { try { f(); return null; } catch (e) { return e; } }
const TMPD = makeTempDir("exec_timeout_");
const T = TMPD.toString();
const timed = (f) => { const t0 = Date.now(); const r = f(); return [r, Date.now() - t0]; };
const SLEEP = ["-c", "sleep 6"];

__kitS.section("no pipe to poll: inherit, ignore, an fd, swapped fds; the deadline still fires", () => {
    const fd = P.open(T + "/out", P.O_WRONLY | P.O_CREAT | P.O_TRUNC);
    const modes = [
        ["ignore+ignore", { stdout: "ignore", stderr: "ignore" }],
        ["inherit+inherit", { stdout: "inherit", stderr: "inherit" }],
        ["fd+fd", { stdout: fd, stderr: fd }],
        ["stdout 2 + stderr 2", { stdout: 2, stderr: 2 }],
        ["stdin inherit, stdout ignore, stderr fd", { stdin: "inherit", stdout: "ignore", stderr: fd }],
    ];
    for (const [name, o] of modes) {
        const [r, ms] = timed(() => Exec("/bin/sh", SLEEP, { ...o, timeoutMs: 300 }));
        ok(r.timedOut === true && r.signal === "SIGTERM" && r.code === null, name + ": timedOut with SIGTERM: " + JSON.stringify(r));
        ok(ms >= 250 && ms < 4000, name + ": returned after the 300 ms deadline, long before the 6 s sleep (" + ms + " ms)");
    }
    P.close(fd);
});

__kitS.section("pipes closed early: the child shuts stdout/stderr then sleeps", () => {
    const [r, ms] = timed(() => Exec("/bin/sh", ["-c", "exec >&- 2>&-; sleep 6"], { timeoutMs: 300 }));
    ok(r.timedOut === true && r.signal === "SIGTERM", "closed pipes still time out: " + JSON.stringify(r));
    ok(ms < 4000, "within the bound (" + ms + " ms)");
});

__kitS.section("SIGTERM ignored with no pipe: SIGKILL after the 2 s grace reaps the whole group", () => {
    const tag = "61." + (Date.now() % 100000);
    const [r, ms] = timed(() => Exec("/bin/sh", ["-c", "trap '' TERM; sleep " + tag + " & while :; do sleep 0.05; done"], { stdout: "ignore", stderr: "ignore", timeoutMs: 200 }));
    ok(r.timedOut === true && r.signal === "SIGKILL", "grace then SIGKILL: " + JSON.stringify(r));
    ok(ms >= 2000 && ms < 6000, "SIGKILL came after the 2 s grace (" + ms + " ms)");
    const left = Exec("/bin/sh", ["-c", "pgrep -f '[s]leep " + tag + "' | wc -l"], { encoding: "utf8" });
    ok(+left.stdout.trim() === 0, "the background grandchild in the group is gone (" + left.stdout.trim() + " left)");
    Exec("/bin/sh", ["-c", "pkill -f 'sleep " + tag + "'; true"]);
});

__kitS.section("controls: fast exits keep their status; no timeout waits for the child", () => {
    let r = Exec("/bin/sh", ["-c", "exit 3"], { stdout: "ignore", stderr: "ignore", timeoutMs: 5000 });
    ok(r.code === 3 && r.timedOut === false && r.signal === null, "fast exit under a timeout: " + JSON.stringify(r));
    const [r2, ms] = timed(() => Exec("/bin/sh", ["-c", "sleep 0.3; exit 4"], { stdout: "inherit", stderr: "inherit" }));
    ok(r2.code === 4 && r2.timedOut === false && ms >= 250, "no timeoutMs: waits for the child (" + ms + " ms) " + JSON.stringify(r2));
    r = Exec("/bin/sh", ["-c", "sleep 0.2; exit 5"], { stdout: "ignore", stderr: "ignore", timeoutMs: 0 });
    ok(r.code === 5 && r.timedOut === false, "timeoutMs 0 means none: " + JSON.stringify(r));
    r = Exec("/bin/sh", ["-c", "echo hi; exit 6"], { timeoutMs: 5000, encoding: "utf8" });
    ok(r.code === 6 && r.stdout === "hi\n" && r.timedOut === false, "piped output and status unchanged: " + JSON.stringify(r));
});

__kitS.section("limit edges and hostile options", () => {
    let [r, ms] = timed(() => Exec("/bin/sh", SLEEP, { stdout: "ignore", stderr: "ignore", timeoutMs: 1 }));
    ok(r.timedOut === true && ms < 4000, "timeoutMs 1 fires (" + ms + " ms)");
    r = Exec("/bin/sh", ["-c", "exit 0"], { stdout: "ignore", stderr: "ignore", timeoutMs: 2 ** 53 });
    ok(r.code === 0 && r.timedOut === false, "2^53 ms: no overflow, the child exits normally");
    r = Exec("/bin/sh", ["-c", "exit 0"], { stdout: "ignore", stderr: "ignore", timeoutMs: Number.MAX_SAFE_INTEGER * 1024 });
    ok(r.code === 0 && r.timedOut === false, "above 2^63 ms clamps (no overflow)");
    ok(thrown(() => Exec("/bin/sh", ["-c", ":"], { stdout: "ignore", timeoutMs: -1 })) instanceof RangeError, "-1 is a RangeError");
    for (const v of [NaN, Infinity, -Infinity, "300", null, 1n])
        ok(thrown(() => Exec("/bin/sh", ["-c", ":"], { stdout: "ignore", timeoutMs: v })) instanceof TypeError, String(v) + " is a TypeError");
    let calls = 0;
    ok(thrown(() => Exec("/bin/sh", ["-c", ":"], { stdout: "ignore", timeoutMs: { valueOf() { calls++; return 10; } } })) instanceof TypeError && calls === 0, "a valueOf object is a TypeError and is never called");
    const e = thrown(() => Exec("/bin/sh", ["-c", ":"], { stdout: "ignore", get timeoutMs() { throw new Error("boom-to"); } }));
    ok(e && e.message === "boom-to", "a throwing getter propagates: " + e);
    let reads = 0;
    const px = new Proxy({}, { get(t, k) { if (k === "timeoutMs") { reads++; return 300; } if (k === "stdout" || k === "stderr") return "ignore"; return undefined; } });
    [r, ms] = timed(() => Exec("/bin/sh", SLEEP, px));
    ok(r.timedOut === true && reads === 1 && ms < 4000, "a Proxy bag: timeoutMs read once, honoured with no pipes (" + reads + " reads, " + ms + " ms)");
});

__kitS.section("an engine interrupt during the wait SIGKILLs the child and throws (CLI --timeout-ms)", () => {
    for (const [name, opts] of [["no pipes", "{ stdout: 'ignore', stderr: 'ignore' }"], ["pipes", "{}"], ["no pipes, with a long timeoutMs", "{ stdout: 'ignore', stderr: 'ignore', timeoutMs: 60000 }"]]) {
        const tag = "62." + (Date.now() % 100000);
        const src = T + "/irq.mjs";
        file.writeFile(src, "import { Exec } from 'dyna:sys';\nconst r = Exec('/bin/sh', ['-c', 'sleep " + tag + "'], " + opts + ");\nprint('LEAK ' + JSON.stringify(r));\n");
        const [r, ms] = timed(() => Exec(BIN, ["--timeout-ms", "300", src], { timeoutMs: 20000, encoding: "utf8" }));
        ok(r.timedOut === false && r.code !== 0 && /interrupted/.test(r.stderr) && !/LEAK/.test(r.stdout), name + ": the script ends with the interrupt: " + JSON.stringify(r));
        ok(ms < 5000, name + ": interrupted long before the sleep ends (" + ms + " ms)");
        const left = Exec("/bin/sh", ["-c", "pgrep -f '[s]leep " + tag + "' | wc -l"], { encoding: "utf8" });
        ok(+left.stdout.trim() === 0, name + ": the child was killed (" + left.stdout.trim() + " left)");
        Exec("/bin/sh", ["-c", "pkill -f 'sleep " + tag + "'; true"]);
    }
});

removeAll(TMPD);
print("test_sys_exec_timeout_stdio: " + n + " checks, " + bad + " failures");
__kitS.end();

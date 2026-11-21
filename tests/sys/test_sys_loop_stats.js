// covers: dyna:sys.loopStats
// sys.loopStats replaces os.loopStats: same counters of this thread's event loop. Oracle: the counters move by the
// events this suite causes (a timer, an fd handler) and an idle await does not inflate them.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_sys_loop_stats");
import { loopStats } from "dyna:sys";
import * as P from "dyna:posix";

let n = 0, bad = 0;
function ok(c, what) { n++; if (!c) { bad++; print("FAIL: " + what); } }
const KEYS = ["waits", "timers", "fdEvents", "messages", "posts", "signals", "watched", "ioWaits", "ioChanges"];

await __kitS.section("shape", async () => {
    const s = loopStats();
    ok(JSON.stringify(Object.keys(s)) === JSON.stringify(KEYS), "keys in order: " + Object.keys(s));
    ok(KEYS.every((k) => Number.isInteger(s[k]) && s[k] >= 0), "non-negative integers");
    ok(loopStats() !== s, "a fresh object per call");
});

await __kitS.section("counters move with events", async () => {
    const a = loopStats();
    await new Promise((r) => setTimeout(r, 5));
    const b = loopStats();
    ok(b.timers >= a.timers + 1, "a timer callback counts: " + a.timers + " -> " + b.timers);
    const [r, w] = P.pipe();
    await new Promise((res) => { P.setReadHandler(r, () => { P.read(r, new Uint8Array(4)); P.setReadHandler(r, null); res(); }); P.write(w, "x"); });
    const c = loopStats();
    ok(c.fdEvents >= b.fdEvents + 1, "an fd handler call counts: " + b.fdEvents + " -> " + c.fdEvents);
    P.close(r); P.close(w);
    ok(c.signals === a.signals, "no signal ran");
});


print("test_sys_loop_stats: " + n + " checks, " + bad + " failures");
__kitS.end();

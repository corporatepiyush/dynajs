// covers: dyna:file.Watcher -- the change callback replaces itself (stop then start) or closes the watcher while it runs
import { suite } from "../lib/kit.js";
import { Watcher, Path, writeFile, makeDir, removeAll } from "dyna:file";
import * as sys from "dyna:sys";
import { closingHook } from "../lib/closing_hook.js";

const t = suite("file-watcher-callback-replace");
const DIR = (sys.getEnv("TMPDIR") || ".").replace(/\/+$/, "") + "/watch-replace-" + sys.pid();
makeDir(DIR, { recursive: true });
t.after(() => removeAll(DIR));
let n = 0;
const wait = (ms) => new Promise((r) => setTimeout(r, ms));
async function emit(seen) { for (let i = 0; i < 100 && !seen.calls; i++) { writeFile(DIR + "/f" + ++n, "x"); await wait(10); } await wait(30); }

// start() on a started watcher takes the new callback, then throws "already started"
const again = (w) => { try { w.start(() => {}); } catch (e) {} };
const cases = {
    "replaces itself": (w) => { w.stop(); again(w); },
    "passes a new callback without stopping": again,
    "closes the watcher": (w) => w.close(),
};
for (const [name, act] of Object.entries(cases)) {
    t.test("the callback " + name, async (a) => {
        const w = new Watcher(new Path(DIR), { debounceMs: 1 });
        const h = closingHook(() => act(w));
        w.start(h.take());
        await emit(h.seen);
        a.eq(h.seen.calls, 1);
        a.eq(h.seen.after, 3);
        w.close();
    });
}

await t.run();

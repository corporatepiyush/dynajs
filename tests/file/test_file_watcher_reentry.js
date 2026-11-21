// covers: contract dyna:file.Watcher -- reentrancy sweep (tests/lib/check_reentry.js): path, options, ignore list and
// the change callback close, stop or restart the watcher mid-call
// timeout: 300
import { reentry } from "../lib/check_reentry.js";
import { Watcher, Path, writeFile, makeDir, removeAll } from "dyna:file";
import * as sys from "dyna:sys";

const DIR = (sys.getEnv("TMPDIR") || ".").replace(/\/+$/, "") + "/reentry-watch-" + sys.pid();
makeDir(DIR, { recursive: true });
let n = 0;
const touch = () => writeFile(DIR + "/f" + ++n, "x");
const wait = (ms) => new Promise((r) => setTimeout(r, ms));

await reentry("test_file_watcher_reentry", {
    "options, callback and event delivery": async (h) => {
        let w = null;
        return {
            run: async () => {
                w = new Watcher(new Path(DIR), h.w("opts", { recursive: true, debounceMs: 1, ignore: ["*.tmp", "*.bak"] }));
                let seen = 0;
                w.start(h.w("cb", () => { seen++; }));
                touch();
                for (let i = 0; i < 100 && !seen; i++) await wait(2);
                touch();
                await wait(10);
                w.stats();
            },
            close: () => w && w.close(),
            actions: { stop: () => w && w.stop(), restart: () => { w.stop(); w.start(() => {}); }, touch },
            expect: ["opts.ignore", "cb"],
        };
    },
    "next() and the iterator, with a then on Object.prototype": async (h) => {
        const w = new Watcher(new Path(DIR), { debounceMs: 1 });
        return {
            run: async () => {
                w.start();
                h.armThen();
                const p = w.next();
                touch();
                await p;
                await w.return();
            },
            close: () => w.close(),
            actions: { stop: () => w.stop(), next: () => w.next() },
        };
    },
}, { after: () => removeAll(DIR) });

// Option getters of glob, FileLock and Watcher throw their own error, and a throwing onChange stays contained.
import { suite } from "../lib/kit.js";
import { glob, FileLock, Watcher, writeFile, makeDir, removeAll } from "dyna:file";
import * as sys from "dyna:sys";

const t = suite("file-option-getter-abrupt");
const DIR = (sys.getEnv("TMPDIR") || ".") + "/dyn-fileabrupt-" + sys.pid;
makeDir(DIR, { recursive: true });
const boom = (key, rest) => Object.defineProperty({ ...rest }, key, { enumerable: true, get() { throw new SyntaxError("opt boom " + key); } });

t.test("glob cwd getter", (a) => { a.throws(() => glob("*", boom("cwd")), /opt boom cwd/); });
for (const key of ["retry", "retryMs"])
    t.test("FileLock " + key + " getter", (a) => { a.throws(() => new FileLock(DIR + "/l", boom(key)), /opt boom/); });
t.test("Watcher option getters", (a) => {
    for (const key of ["recursive", "debounceMs", "ignore"])
        a.throws(() => new Watcher(DIR, boom(key)), /opt boom/);
});

t.test("a throwing onChange leaves later events and next() working", async (a) => {
    const dir = DIR + "/w";
    makeDir(dir);
    const w = new Watcher(dir);
    let calls = 0;
    w.start(() => { calls++; throw new Error("handler boom"); });
    try {
        for (const name of ["one", "two"]) {
            const pull = w.next();
            writeFile(dir + "/" + name, "x");
            const r = await pull;
            a.eq(r.done, false);
        }
        a.ok(calls >= 2, "handler ran for both");
        const last = w.return();
        a.eq((await last).done, true);
        a.eq((await w.next()).done, true);
    } finally {
        w.close();
    }
});

t.after(() => removeAll(DIR));
await t.run();

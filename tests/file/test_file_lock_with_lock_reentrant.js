// withLock keeps the native lock pointer across the user callback: the callback may close or re-enter the lock.
import { suite } from "../lib/kit.js";
import { FileLock } from "dyna:file";
import { removeQuiet } from "../lib/sysio.js";
import * as sys from "dyna:sys";

const t = suite("file-lock-with-lock-reentrant");
const PATH = (sys.getEnv("TMPDIR") || ".") + "/dyn-lock-" + sys.pid + ".lck";

t.test("a callback that closes the lock releases it exactly once", (a) => {
    const l = new FileLock(PATH);
    a.eq(l.withLock(() => { l.close(); new FileLock(PATH).close(); return 7; }), 7);
    a.eq(l.closed, true);
    new FileLock(PATH).close();
});

t.test("a callback that re-enters withLock releases once", (a) => {
    const l = new FileLock(PATH);
    a.eq(l.withLock(() => l.withLock(() => 5) + 1), 6);
    a.eq(l.closed, true);
    a.throws(() => l.withLock(() => 1), /closed/);
    new FileLock(PATH).close();
});

t.test("a callback that closes and throws propagates", (a) => {
    const l = new FileLock(PATH);
    a.throws(() => l.withLock(() => { l.dispose(); throw new Error("lock boom"); }), /lock boom/);
    new FileLock(PATH).close();
});

t.after(() => removeQuiet(PATH));
await t.run();

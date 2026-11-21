// covers: dyna:file.Watcher
// A path that is replaced (atomic write, subdirectory removed and made again) is watched as the new file: later in-place writes
// are still reported. A refused second start() keeps the first callback.
// Mutant: dyn_watch_arm_entry keeping the descriptor of a path whose inode changed.
import { Watcher, writeFile, makeDir, removeAll, makeTempDir } from "dyna:file";
import { suite } from "../lib/kit.js";

const t = suite("file-watch-rearm");
const dir = String(makeTempDir("rearm"));
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const events = [];
let w;
const seen = async (kind, path) => {
    for (let i = 0; i < 300; i++) {
        const at = events.findIndex((e) => e.kind === kind && e.path === path);
        if (at >= 0) { events.length = 0; return true; }
        await sleep(10);
    }
    return false;
};

t.before(() => {
    writeFile(dir + "/f", "one");
    makeDir(dir + "/sub");
    writeFile(dir + "/sub/g", "x");
    w = new Watcher(dir, { debounceMs: 10 });
    w.start((e) => events.push(e));
});
t.after(() => { if (w) w.close(); removeAll(dir); });

t.test("writes after an atomic replace", async (a) => {
    writeFile(dir + "/f", "two!", { atomic: true, fsync: false });
    a.ok(await seen("change", "f"), "the replace");
    for (const round of [1, 2]) {
        writeFile(dir + "/f", "more", { append: true });
        a.ok(await seen("change", "f"), "append " + round);
    }
});

t.test("a subdirectory removed and made again", async (a) => {
    removeAll(dir + "/sub");
    makeDir(dir + "/sub");
    writeFile(dir + "/sub/g", "y");
    a.ok(await seen("change", "sub/g"), "the new file");
    writeFile(dir + "/sub/g", "z", { append: true });
    a.ok(await seen("change", "sub/g"), "append inside");
    writeFile(dir + "/sub/h", "new");
    a.ok(await seen("add", "sub/h"), "create inside");
});

t.test("second start keeps the first callback", async (a) => {
    let other = 0;
    a.throws(() => w.start(() => other++), /already started/);
    events.length = 0;
    writeFile(dir + "/k", "k");
    a.ok(await seen("add", "k"), "first callback");
    a.eq(other, 0);
});

t.test("option values", (a) => {
    for (const debounceMs of [-1, NaN, Infinity, 2 ** 31, "x"]) a.throws(() => new Watcher(dir, { debounceMs }), RangeError, String(debounceMs));
    for (const ignore of ["*.tmp", 5, {}]) a.throws(() => new Watcher(dir, { ignore }), TypeError, String(ignore));
    new Watcher(dir, { debounceMs: 0, ignore: [] }).close();
});

await t.run();

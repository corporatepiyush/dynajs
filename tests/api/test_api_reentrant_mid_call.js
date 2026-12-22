// D12 triage (native handle resolved, then argument coercion runs user JS): each flagged verb gets an argument whose coercion
// re-enters the same object (writes, resets, grows, shrinks it, or releases its lock). Every call must finish or throw an Error;
// on .obj-san/dynajs a stale pointer is an ASan report. Not mutation-proven: no reachable fault was found to inject.
import { suite } from "../lib/kit.js";
import { RateLimiter } from "dyna:net";
import { XmlWriter } from "dyna:xml";
import { RStarTree } from "dyna:mmapds";
import { Sanitizer } from "dyna:html";
import { Expression } from "dyna:mathx";
import { FileLock, remove } from "dyna:file";
import * as sys from "dyna:sys";

const t = suite("api-reentrant-mid-call");
const done = (a, fn) => { try { fn(); } catch (e) { a.ok(e instanceof Error, String(e)); return; } a.ok(true, "completed"); };
const big = "x".repeat(1 << 16);

t.test("XmlWriter text and open attrs re-enter the writer", (a) => {
    for (let round = 0; round < 10; round++) {
        const w = new XmlWriter();
        w.open("a");
        done(a, () => w.text({ toString() { for (let i = 0; i < 200; i++) { w.text(big); w.open("b" + i); w.close(); } w.finish(); return "t"; } }));
        done(a, () => w.open("c", { get a() { for (let i = 0; i < 200; i++) w.text(big); w.finish(); return "v"; } }));
        a.ok(typeof w.toString() === "string");
    }
});
t.test("RateLimiter allow/tokens/reset re-enter the table", (a) => {
    for (let round = 0; round < 10; round++) {
        const rl = new RateLimiter({ tokensPerSec: 5, burst: 5, slots: 16, grow: true });
        done(a, () => rl.allow({ toString() { rl.reset(); for (let i = 0; i < 2000; i++) rl.allow("k" + i); return "key"; } }));
        done(a, () => rl.allow("k", { valueOf() { rl.reset(); for (let i = 0; i < 2000; i++) rl.allow("z" + i); return 1; } }));
        done(a, () => rl.tokens({ toString() { rl.reset(); return "k"; } }));
        done(a, () => rl.reset({ toString() { for (let i = 0; i < 5000; i++) rl.allow("q" + i); rl.reset(); return "k"; } }));
    }
});
t.test("RStarTree nearest/search/insert/remove while the tree grows and shrinks", (a) => {
    for (let round = 0; round < 10; round++) {
        const tr = new RStarTree({ dims: 2 });
        for (let i = 0; i < 300; i++) tr.insert([i, i], [i + 1, i + 1], i);
        const grow = () => { for (let i = 300; i < 900; i++) tr.insert([i, i], [i + 1, i + 1], i); for (let i = 0; i < 250; i++) tr.remove([i, i], [i + 1, i + 1], i); };
        const pt = [5, 5]; Object.defineProperty(pt, 1, { get() { grow(); return 5; } });
        done(a, () => tr.nearest(pt, 5));
        done(a, () => tr.nearest([1, 1], { valueOf() { grow(); return 3; } }));
        const lo = [0, 0]; Object.defineProperty(lo, 1, { get() { grow(); return 0; } });
        done(a, () => tr.search(lo, [1000, 1000]));
        done(a, () => tr.insert(lo, [2, 2], { valueOf() { grow(); return 77777; } }));
        done(a, () => tr.remove(lo, [1, 1], { valueOf() { grow(); return 1; } }));
    }
});
t.test("Sanitizer.clean and Expression.eval re-enter themselves", (a) => {
    const s = new Sanitizer({ allow: { p: [], a: ["href"] } });
    done(a, () => s.clean({ toString() { for (let i = 0; i < 50; i++) s.clean("<p>x</p>"); return "<p onclick=1>a</p>"; } }));
    const e = new Expression("a * x^2 + b");
    done(a, () => e.eval({ get a() { for (let i = 0; i < 50; i++) e.eval({ a: 1, x: 2, b: 3 }); return 1; }, x: 2, b: 3 }));
});
t.test("FileLock.withLock closes and re-locks from inside fn", (a) => {
    const lp = (sys.getEnv("TMPDIR") || ".") + "/dyn-reent-" + sys.pid() + ".lck";
    const l = new FileLock(lp);
    done(a, () => l.withLock(() => { try { l.close(); } catch {} try { l.withLock(() => 1); } catch {} return 1; }));
    try { remove(lp); } catch {}
});
await t.run();

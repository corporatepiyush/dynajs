// covers: c:src/modules/libc/libc-worker.c
// The global Worker (one class, one ctor per context) is defined in every context, inside workers too, where
// Worker.parent is the port back. Oracle: identity checks and a round trip of messages through a worker that uses the global.
import { sections as __kitSections } from "../lib/kit.js";
import { makeTempDir, removeAll } from "dyna:file";
const __kitS = __kitSections("test_worker_global");
import { Exec, getEnv, pid } from "dyna:sys";
import * as P from "dyna:posix";

let n = 0, bad = 0;
function ok(c, what) { n++; if (!c) { bad++; print("FAIL: " + what); } }
function eq(a, b, what) { const x = JSON.stringify(a), y = JSON.stringify(b); ok(x === y, what + " (got " + x + ", want " + y + ")"); }
const BIN = getEnv("DYNAJS") || "./dynajs";
const TMPD = makeTempDir("wglobal_");
const TMP = TMPD.toString() + "/t";
function put(path, s) { const fd = P.open(path, P.O_WRONLY | P.O_CREAT | P.O_TRUNC, 0o600); P.write(fd, s); P.close(fd); return path; }
function run(src, flags = []) { const r = Exec(BIN, [...flags, put(TMP + "_main.js", src)], { timeoutMs: 20000 }); return { code: r.code, out: String(r.stdout).trim(), err: String(r.stderr) }; }

await __kitS.section("descriptor and identity", async () => {
    const d = Object.getOwnPropertyDescriptor(globalThis, "Worker");
    eq([typeof d.value, d.writable, d.enumerable, d.configurable], ["function", true, false, true], "a writable, configurable, non-enumerable global");
    eq(Worker.parent, null, "Worker.parent is null on the main thread");
    ok(typeof Worker.prototype.postMessage === "function", "postMessage on the prototype");
});

await __kitS.section("round trip through a worker using the globals", async () => {
    put(TMP + "_w.js", `Worker.parent.onmessage = (m) => { Worker.parent.postMessage({ echo: m.data, hasWorker: typeof Worker, parentIsPort: typeof Worker.parent.postMessage }); Worker.parent.onmessage = null; };`);
    const w = new Worker(TMP + "_w.js");
    const got = await new Promise((res) => { w.onmessage = (m) => { w.onmessage = null; res(m.data); }; w.postMessage([1, "two"]); });
    eq(got, { echo: [1, "two"], hasWorker: "function", parentIsPort: "function" }, "the worker sees Worker and Worker.parent");
    put(TMP + "_w2.js", `try { new Worker("x.js"); Worker.parent.postMessage("no throw"); } catch (e) { Worker.parent.postMessage(e.constructor.name); }`);
    const w2 = new Worker(TMP + "_w2.js");
    eq(await new Promise((res) => { w2.onmessage = (m) => { w2.onmessage = null; res(m.data); }; }), "TypeError", "a worker cannot create a worker");
});

await __kitS.section("hostile construction", async () => {
    for (const [what, f] of [["no args", () => new Worker()], ["called without new", () => Worker("x.js")], ["toString throws", () => new Worker({ toString() { throw new SyntaxError("t"); } })], ["NUL in the path", () => new Worker("a\0.js")], ["null", () => new Worker(null)]]) {
        let e = null;
        try { f(); } catch (x) { e = x; }
        ok(e instanceof Error, what + " throws: " + e);
    }
    const r = run(`try { new Worker("does-not-exist-${pid()}.js"); } catch (e) { print("sync", e.constructor.name); }`);
    ok(r.code !== null, "a missing worker script does not crash the process: " + r.out + r.err.slice(0, 80));
});

removeAll(TMPD);
print("test_worker_global: " + n + " checks, " + bad + " failures");
__kitS.end();

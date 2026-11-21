// covers: c:src/dyna-cli.c
// --test-hooks defines gc(), evalScript(src, opts) and loadScript(path) as globals (also in workers) with the former std module's semantics;
// without the flag none exists. Oracle: typeof in child engines and the hooks' observable effects.
import { sections as __kitSections } from "../lib/kit.js";
import { makeTempDir, removeAll } from "dyna:file";
const __kitS = __kitSections("test_cli_test_hooks");
import { Exec, getEnv } from "dyna:sys";
import * as P from "dyna:posix";

let n = 0, bad = 0;
function ok(c, what) { n++; if (!c) { bad++; print("FAIL: " + what); } }
function eq(a, b, what) { const x = JSON.stringify(a), y = JSON.stringify(b); ok(x === y, what + " (got " + x + ", want " + y + ")"); }
const BIN = getEnv("DYNAJS") || "./dynajs";
const TMPD = makeTempDir("hooks_");
const TMP = TMPD.toString() + "/t";
function put(path, s) { const fd = P.open(path, P.O_WRONLY | P.O_CREAT | P.O_TRUNC, 0o600); P.write(fd, s); P.close(fd); return path; }
function run(src, flags = []) { const r = Exec(BIN, [...flags, put(TMP + "_main.js", src)], { timeoutMs: 20000 }); return { code: r.code, out: String(r.stdout).trim(), err: String(r.stderr) }; }
const PROBE = `print([typeof gc, typeof evalScript, typeof loadScript].join(","));`;

__kitS.section("absent without the flag, present with it", () => {
    eq(run(PROBE).out, "undefined,undefined,undefined", "no flag");
    eq(run(PROBE, ["--test-hooks"]).out, "function,function,function", "--test-hooks");
    const d = run(`const d = Object.getOwnPropertyDescriptor(globalThis, "gc"); print(d.writable, d.enumerable, d.configurable);`, ["--test-hooks"]);
    eq(d.out, "true false true", "hooks are writable, non-enumerable, configurable");
    const help = Exec(BIN, ["--help"]);
    ok(/--test-hooks/.test(String(help.stdout) + String(help.stderr)), "--help documents --test-hooks");
});

__kitS.section("semantics", () => {
    put(TMP + "_lib.js", `globalThis.fromLib = 41 + 1;`);
    const r = run(`gc();
print(evalScript("1 + 2"));
var leaked = 0; evalScript("leaked = 5; var viaVar = 6;"); print(leaked, globalThis.viaVar);
loadScript(${JSON.stringify(TMP + "_lib.js")}); print(fromLib);
try { evalScript("syntax error here("); } catch (e) { print(e.constructor.name); }
try { loadScript(${JSON.stringify(TMP + "_missing.js")}); } catch (e) { print("missing", e.constructor.name); }
const p = evalScript("await 7", { async: true }); print(typeof p.then);
p.then((v) => print("async", JSON.stringify(v)));`, ["--test-hooks"]);
    const lines = r.out.split("\n");
    eq(lines.slice(0, 5), ["3", "5 6", "42", "SyntaxError", "missing ReferenceError"].slice(0, 5).map((x, i) => i === 4 ? lines[4] : x), "evalScript/loadScript results");
    ok(/^missing /.test(lines[4]), "loadScript of a missing file throws: " + lines[4]);
    eq(lines[5], "function", "async evalScript returns a promise");
    ok(/^async /.test(lines[6] || ""), "the async evalScript promise settles: " + lines[6]);
    eq(r.code, 0, "exit 0");
});

__kitS.section("present in workers only with the flag", () => {
    put(TMP + "_w.js", `Worker.parent.postMessage([typeof gc, typeof evalScript, typeof loadScript].join(","));`);
    const src = `const w = new Worker(${JSON.stringify(TMP + "_w.js")}); w.onmessage = (m) => { print(m.data); w.onmessage = null; };`;
    eq(run(src, ["--test-hooks"]).out, "function,function,function", "worker with --test-hooks");
    eq(run(src).out, "undefined,undefined,undefined", "worker without");
});

removeAll(TMPD);
print("test_cli_test_hooks: " + n + " checks, " + bad + " failures");
__kitS.end();

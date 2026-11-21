// covers: c:src/dyna-cli.c
// P-POSIX phase C: the QuickJS "std" and "os" modules and the --std flag are gone. A script that imports either fails with a
// module-not-found error (static and dynamic import), --std is an unknown option (exit 1, usage on stderr), and the globals
// that used to come from os/std keep working without them (timers, performance.now, Worker, print/console).
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_module_gating");
import { Exec, args } from "dyna:sys";
import * as file from "dyna:file";

let n = 0, bad = 0;
const ok = (c, what) => { n++; if (!c) { bad++; print("FAIL: " + what); } };
const BIN = args()[0];
const T = file.makeTempDir("gating_").toString();
const run = (argv, src) => { const p = T + "/probe_" + n + ".js"; if (src !== undefined) file.writeFile(p, src); return Exec(BIN, src === undefined ? argv : [...argv, p], { timeoutMs: 20000 }); };

__kitS.section("--std is an unknown option", () => {
    const r = run(["--std", "-e", "print(1)"]);
    ok(r.code === 1 && !r.timedOut, "--std exits 1, got " + r.code);
    ok(/unknown option '--std'/.test(r.stderr), "stderr names the option: " + String(r.stderr).split("\n")[0]);
    ok(!/^1$/m.test(r.stdout), "the script did not run");
    const h = Exec(BIN, ["--help"]);
    ok(!/--std\b/.test(String(h.stdout) + String(h.stderr)), "--help no longer lists --std");
});
__kitS.section("std and os are not modules", () => {
    for (const m of ["std", "os"]) {
        const s = run([], `import * as x from "${m}";\nprint("LOADED", typeof x);\n`);
        ok(s.code !== 0 && !/LOADED/.test(s.stdout), "static import of " + m + " fails, code " + s.code);
        ok(/could not load module filename '${m}'|module not found|could not load module/.test(s.stderr), "static import of " + m + " names the module: " + String(s.stderr).split("\n")[0]);
        const d = run([], `let e = null; try { await import("${m}"); } catch (x) { e = x; }\nprint(e ? "REJECTED " + e.name + ": " + e.message : "LOADED");\n`);
        ok(d.code === 0 && new RegExp("REJECTED \\w*Error: .*" + m).test(d.stdout), "dynamic import of " + m + " rejects catchably: " + String(d.stdout).trim());
    }
    const g = run([], 'print(typeof std, typeof os);\n');
    ok(String(g.stdout).trim() === "undefined undefined", "no std/os globals: " + String(g.stdout).trim());
});
__kitS.section("the globals that came from os/std still work", () => {
    const r = run([], 'const t0 = performance.now(); setTimeout(() => { const id = setInterval(() => {}, 5); clearInterval(id); console.log("timer", performance.now() - t0 >= 9, typeof Worker, typeof print, typeof queueMicrotask); }, 10);\n');
    ok(String(r.stdout).trim() === "timer true function function function", "timers/performance/Worker/print: " + String(r.stdout).trim() + String(r.stderr).slice(0, 200));
});
file.removeAll(T);
print("test_module_gating: " + n + " checks, " + bad + " failures");
__kitS.end();

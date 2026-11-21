// covers: dyna:sys.exit
// sys.exit replaces std.exit: buffered print/console output is flushed, atexit teardown runs, the code is strict 0..255,
// and a stdout write failure not yet reported turns exit(0) into 1. Oracle: the child process's own exit status and output.
import { sections as __kitSections } from "../lib/kit.js";
import { makeTempDir, removeAll } from "dyna:file";
const __kitS = __kitSections("test_sys_exit");
import { Exec, exit, getEnv } from "dyna:sys";

let n = 0, bad = 0;
function ok(c, what) { n++; if (!c) { bad++; print("FAIL: " + what); } }
function eq(a, b, what) { const x = JSON.stringify(a), y = JSON.stringify(b); ok(x === y, what + " (got " + x + ", want " + y + ")"); }
const BIN = getEnv("DYNAJS") || "./dynajs";
const TMPD = makeTempDir("sys_exit_");
const TMP = TMPD.toString() + "/t";
let k = 0;
function run(src, flags = []) {
    const path = TMP + "_" + (k++) + ".js";
    Exec("/bin/sh", ["-c", "cat > \"$0\"", path], { input: src });
    const r = Exec(BIN, [...flags, path], { timeoutMs: 20000 });
    return { code: r.code, out: String(r.stdout), err: String(r.stderr) };
}
const H = `import { exit } from "dyna:sys";\n`;
function writeScript(src) { const path = TMP + "_" + (k++) + ".js"; Exec("/bin/sh", ["-c", "cat > \"$0\"", path], { input: src }); return path; }

__kitS.section("codes and output flushing", () => {
    eq(run(H + `exit(7);`).code, 7, "exit(7)");
    eq(run(H + `exit();`).code, 0, "exit() is 0");
    eq(run(H + `exit(255);`).code, 255, "exit(255)");
    eq(run(H + `exit(0);`).code, 0, "exit(0)");
    eq(run(H + `exit(-0);`).code, 0, "exit(-0) is 0");
    const big = run(H + `let s = ""; for (let i = 0; i < 20000; i++) s += "line " + i + "\\n"; print(s); console.log("tail"); exit(3);`);
    eq([big.code, big.out.split("\n").length, big.out.trimEnd().endsWith("tail")], [3, 20003, true], "buffered print/console output is flushed before exit");
    const after = run(H + `print("before"); exit(4); print("after");`);
    eq([after.code, after.out], [4, "before\n"], "nothing runs after exit");
    const fin = run(H + `try { exit(5); } finally { print("finally"); }`);
    eq([fin.code, fin.out], [5, ""], "a finally block does not run: exit does not unwind");
    const imm = run(H + `setTimeout(() => print("timer"), 0); Promise.resolve().then(() => print("micro")); exit(6);`);
    eq([imm.code, imm.out], [6, ""], "pending timers and microtasks do not run");
});

__kitS.section("argument checks throw and do not exit", () => {
    for (const [arg, kind] of [["256", "RangeError"], ["-1", "RangeError"], ["1.5", "RangeError"], ["NaN", "RangeError"], ["Infinity", "RangeError"], ["2 ** 32 + 7", "RangeError"], ["7n", "TypeError"], ["Symbol()", "TypeError"]]) {
        const r = run(H + `try { exit(${arg}); } catch (e) { print(e.constructor.name); exit(9); }`);
        eq([r.code, r.out.trim()], [9, kind], "exit(" + arg + ") throws " + kind);
    }
    const hv = run(H + `let calls = 0; try { exit({ valueOf() { calls++; throw new SyntaxError("x"); } }); } catch (e) { print(e.constructor.name, calls); exit(9); }`);
    eq([hv.code, hv.out.trim()], [9, "SyntaxError 1"], "a throwing valueOf propagates (std.exit swallowed it)");
    const ok7 = run(H + `exit({ valueOf() { return 7; } });`);
    eq(ok7.code, 7, "valueOf is honoured");
    const str = run(H + `exit("12");`);
    eq(str.code, 12, "numeric strings convert like ToNumber");
});

__kitS.section("stdout write failures and workers", () => {
    const piped = (code) => {
        const mark = TMP + "_gone" + (k++);
        const path = writeScript(`import { stdout } from "dyna:stream";\nimport { exit } from "dyna:sys";\nimport { exists } from "dyna:file";\nconst w = stdout().getWriter();\nawait w.write("first\\n");\nconst end = Date.now() + 15000;\nwhile (!exists(${JSON.stringify(mark)}) && Date.now() < end) await new Promise((r) => setTimeout(r, 5));\nawait w.write("x");\nexit(${code});\n`);
        const r = Exec("/bin/sh", ["-c", "set -o pipefail; \"$0\" \"$1\" | { head -c 6 > /dev/null; exec 0<&-; : > \"$2\"; }; echo rc=$? >&2", BIN, path, mark], { timeoutMs: 20000 });
        return String(r.stderr);
    };
    const r0 = piped(0);
    ok(/stdout: write failed: Broken pipe/.test(r0) && /rc=1\n$/.test(r0), "exit(0) after an unreported failed stdout write prints it and exits 1: " + JSON.stringify(r0));
    const r3 = piped(3);
    ok(/rc=3\n$/.test(r3), "a nonzero code is kept: " + JSON.stringify(r3));
    const w = run(`import * as file from "dyna:file";
const path = ${JSON.stringify(TMP + "_w.js")};
file.writeFile(path, 'import { exit } from "dyna:sys"; print("worker"); exit(11);');
new Worker(path); setTimeout(() => { print("main survived"); }, 3000);`);
    ok(w.code === 11 && w.out.includes("worker") && !w.out.includes("main survived"), "exit in a worker ends the process: " + w.code + " " + JSON.stringify(w.out));
});

__kitS.section("exit is a function of the module", () => {
    ok(typeof exit === "function" && exit.length === 1, "exported with length 1");
});

removeAll(TMPD);
print("test_sys_exit: " + n + " checks, " + bad + " failures");
__kitS.end();

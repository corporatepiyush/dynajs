// bench_unicode_api.js [--sizes a,b] [--kinds ascii,mixed] -- JS-level cost of dyna:unicode per text size: width(string) vs width(UTF-8 bytes) shows the string -> UTF-8 copy,
// compared with the engine's String#displayWidth; peak RSS per size (one child process each) and growth over repeated calls (plateau check). Rows: TSV on stdout.
import * as sys from "dyna:sys";
import { Exec } from "dyna:sys";
import * as U from "dyna:unicode";

const args = scriptArgs.slice(1);
const opt = (k, d) => { const i = args.indexOf(k); return i >= 0 ? args[i + 1] : d; };
const MIXED = "the quick brown fox jumps over é 中文 👨‍👩‍👧 lazy dog. ";
const ASCII = "the quick brown fox jumps over a lazy dog and runs away. ";

function make(kind, bytes) {
    const unit = kind === "ascii" ? ASCII : MIXED;
    const ub = new TextEncoder().encode(unit).length;
    return unit.repeat(Math.max(1, Math.ceil(bytes / ub)));
}

function best(fn, bytes, reps) {
    const inner = Math.max(1, Math.floor(4194304 / bytes));
    let b = Infinity;
    for (let r = 0; r < reps; r++) {
        const t = performance.now();
        for (let i = 0; i < inner; i++) fn();
        const d = (performance.now() - t) / inner;
        if (d < b) b = d;
    }
    return b;
}

if (args[0] === "--one") {
    const kind = args[1], bytes = +args[2];
    const s = make(kind, bytes);
    const buf = new TextEncoder().encode(s);
    const reps = bytes >= 1048576 ? 5 : 9;
    const w = U.width(s);
    const rows = [
        ["width(string)", () => U.width(s)],
        ["width(bytes)", () => U.width(buf)],
        ["countGraphemes(bytes)", () => U.countGraphemes(buf)],
        ["String#displayWidth", () => s.displayWidth()],
        ["truncate(string,80)", () => U.truncate(s, 80)],
    ];
    for (const [name, fn] of rows) {
        const ms = best(fn, buf.length, reps);
        console.log([name, kind, buf.length, ms.toFixed(5), (buf.length / 1048576 / (ms / 1e3)).toFixed(0), (sys.rusage().maxrss / 1048576).toFixed(1), w].join("\t"));
    }
} else if (args[0] === "--growth") {
    const s = make("mixed", 1048576);
    const marks = [];
    for (let i = 1; i <= 3000; i++) {
        U.width(s);
        if (i === 1 || i === 100 || i === 1000 || i === 3000) marks.push("calls=" + i + " maxrss=" + (sys.rusage().maxrss / 1048576).toFixed(1) + "MB");
    }
    console.log("growth width(1 MiB mixed string)\t" + marks.join("\t"));
} else {
    const sizes = opt("--sizes", "64,512,4096,16384,262144,1048576,16777216").split(",").map(Number);
    const kinds = opt("--kinds", "ascii,mixed").split(",");
    console.log("api\tkind\tutf8 bytes\tms/call\tMB/s\tpeak RSS MB (process)\tcolumns");
    for (const k of kinds) for (const n of sizes) {
        const r = Exec("./dynajs", [scriptArgs[0], "--one", k, String(n)], { maxBuffer: 1 << 20, timeoutMs: 300000 });
        console.log(String(r.stdout).trim() || "FAILED " + k + " " + n + " " + String(r.stderr).slice(0, 200));
    }
    const g = Exec("./dynajs", [scriptArgs[0], "--growth"], { maxBuffer: 1 << 20, timeoutMs: 300000 });
    console.log(String(g.stdout).trim());
}

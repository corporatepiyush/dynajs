// Usage: ./dynajs tests/lexparse/bench_lexparse_lexer.js [--budget-ms N] [--max-size BYTES]: Lexer.tokenize CPU, RSS and bytes per token over N=16..1M, then RSS growth over repeated runs.
import * as sys from "dyna:sys";
import { Lexer } from "dyna:lexparse";

const args = scriptArgs.slice(1);
const opt = (name, def) => { const i = args.indexOf(name); return i >= 0 ? Number(args[i + 1]) : def; };
const BUDGET = opt("--budget-ms", 400);
const MAX = opt("--max-size", 1 << 20);

const lx = new Lexer([
    { name: "ws", pattern: "[ \\t\\r\\n]+", skip: true },
    { name: "comment", pattern: "//[^\\n]*", skip: true },
    { name: "kw", pattern: "if|else|while|for|return|function|const|let|var" },
    { name: "id", pattern: "[a-zA-Z_$][a-zA-Z0-9_$]*" },
    { name: "num", pattern: "\\d+(?:\\.\\d+)?(?:[eE][-+]?\\d+)?|0[xX][0-9a-fA-F]+" },
    { name: "str", pattern: "\"(?:[^\"\\\\\\n]|\\\\.)*\"|'(?:[^'\\\\\\n]|\\\\.)*'" },
    { name: "op", pattern: "[-+*/%=<>!&|^~]=?|&&|\\|\\||=>|[(){}\\[\\];,.:?]" },
]);
const unit = "function add(a, b) { return a + b * 0x1F; } // sum\nlet s = \"hi\\n\" + 3.5e2; if (x >= 10 && y !== 'q') { while (n--) f(n); }\n";
const text = (n) => unit.repeat(Math.ceil(n / unit.length)).slice(0, n);

print(`lexer: ${lx.ruleCount} rules, ${lx.stateCount} states, ${lx.classCount} byte classes`);
print("size\tbytes_per_s\tns_per_byte\ttokens\tcols_B_per_tok\tcpu_ms\trss_MiB");
let sink = 0;
for (let n = 16; n <= MAX; n *= 16) {
    const src = text(n);
    const bytes = new TextEncoder().encode(src);
    let reps = 0;
    const c0 = sys.cpuUsage(), t0 = performance.now();
    let r;
    do { r = lx.tokenize(bytes); sink += r.count; reps++; } while (performance.now() - t0 < BUDGET);
    const wall = (performance.now() - t0) / 1000, c1 = sys.cpuUsage();
    const cpu = ((c1.user + c1.system) - (c0.user + c0.system)) / 1000;
    const perRep = wall / reps;
    print(`${n}\t${(n / perRep / 1e6).toFixed(1)}MB/s\t${(perRep * 1e9 / n).toFixed(2)}\t${r.count}\t${((r.kinds.byteLength + r.starts.byteLength + r.ends.byteLength) / Math.max(1, r.count)).toFixed(1)}\t${cpu.toFixed(0)}\t${(sys.rusage().maxrss / 1048576).toFixed(1)}`);
}
const big = new TextEncoder().encode(text(Math.min(MAX, 1 << 20)));
const base = sys.rusage().maxrss;
let last = 0;
for (let i = 0; i < 40; i++) { sink += lx.tokenize(big).count; last = sys.rusage().maxrss; }
print(`growth over 40 runs of ${big.length} bytes: peak RSS ${(base / 1048576).toFixed(1)} -> ${(last / 1048576).toFixed(1)} MiB`);
if (sink < 0) print(sink);

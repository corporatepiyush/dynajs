// Usage: ./dynajs tests/lexparse/bench_lexparse_parser.js [--budget-ms N] [--max-size BYTES]: Parser.parse CPU, RSS and bytes per node over N=16..1M input bytes (JSON, expressions), then RSS growth over repeated runs.
import * as sys from "dyna:sys";
import { Lexer, Parser } from "dyna:lexparse";

const args = scriptArgs.slice(1);
const opt = (name, def) => { const i = args.indexOf(name); return i >= 0 ? Number(args[i + 1]) : def; };
const BUDGET = opt("--budget-ms", 400);
const MAX = opt("--max-size", 1 << 20);

const jl = new Lexer([
    { name: "ws", pattern: "[ \\t\\n]+", skip: true },
    { name: "str", pattern: "\"(?:[^\"\\\\]|\\\\.)*\"" },
    { name: "num", pattern: "-?\\d+(?:\\.\\d+)?(?:[eE][-+]?\\d+)?" },
    { name: "lit", pattern: "true|false|null" },
    { name: "punct", pattern: "[{}\\[\\],:]" },
]);
const jp = new Parser(`
value <- obj / arr / str / num / lit
obj <- ~"{" (pair (~"," pair)*)? ~"}"
pair <- str ~":" value
arr <- ~"[" (value (~"," value)*)? ~"]"
`, jl);
const el = new Lexer([
    { name: "ws", pattern: "[ \\t]+", skip: true },
    { name: "num", pattern: "\\d+" },
    { name: "id", pattern: "[a-z]+" },
    { name: "op", pattern: "\\*\\*|[-+*/(),]" },
]);
const ep = new Parser(`
program <- expr
expr <- pratt primary { infix left 10 "+" "-"; infix left 20 "*" "/"; infix right 30 "**"; prefix 40 "-"; postfix 50 call }
primary <- num / id / ~"(" expr ~")"
call <- ~"(" (expr (~"," expr)*)? ~")"
`, el);

const jsonUnit = "{\"id\": 12345, \"name\": \"widget\", \"tags\": [\"a\", \"b\", \"c\"], \"price\": 19.99, \"ok\": true, \"meta\": {\"x\": null, \"y\": [1, 2, 3]}}";
const jsonText = (n) => "[" + Array.from({ length: Math.max(1, Math.ceil(n / (jsonUnit.length + 2))) }, () => jsonUnit).join(", ") + "]";
const exprUnit = "a + b * (c - 12) ** 2 / f(x, y + 1) - -z";
const exprText = (n) => Array.from({ length: Math.max(1, Math.ceil(n / (exprUnit.length + 3))) }, () => exprUnit).join(" + ");

let sink = 0;
for (const [label, p, text] of [["json", jp, jsonText], ["expr", ep, exprText]]) {
    print(`${label}: ${p.rules.length} rules; lexer ${p.lexer.stateCount} states`);
    print("input_B\tMB/s\tns_per_byte\tnodes\tnode_B_each\tcpu_ms\trss_MiB");
    for (let n = 16; n <= MAX; n *= 16) {
        const src = text(n);
        const bytes = new TextEncoder().encode(src);
        let reps = 0, r;
        const c0 = sys.cpuUsage(), t0 = performance.now();
        do { r = p.parse(bytes); sink += r.tree.size; reps++; } while (performance.now() - t0 < BUDGET);
        const wall = (performance.now() - t0) / 1000, c1 = sys.cpuUsage();
        const cpu = (c1.user + c1.system) - (c0.user + c0.system);
        print(`${bytes.length}\t${(bytes.length / (wall / reps) / 1e6).toFixed(1)}\t${((wall / reps) * 1e9 / bytes.length).toFixed(1)}\t${r.tree.size}\t${(r.tree.memoryUsage / r.tree.size).toFixed(1)}\t${cpu.toFixed(0)}\t${(sys.rusage().maxrss / 1048576).toFixed(1)}`);
    }
}
const big = new TextEncoder().encode(jsonText(Math.min(MAX, 1 << 20)));
const base = sys.rusage().maxrss;
let last = 0;
for (let i = 0; i < 30; i++) { sink += jp.parse(big).tree.size; last = sys.rusage().maxrss; }
print(`growth over 30 json parses of ${big.length} bytes: peak RSS ${(base / 1048576).toFixed(1)} -> ${(last / 1048576).toFixed(1)} MiB`);
if (sink < 0) print(sink);

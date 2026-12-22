// Baseline for bench_args.js, one row per process: node bench_args_node.mjs parse|pos|growth N [rounds] with node's util.parseArgs.
import { parseArgs } from "node:util";

const [mode, ns, rs] = process.argv.slice(2);
const n = Number(ns || 1024);
const rss = () => Math.round(process.resourceUsage().maxRSS);
const base = rss();
const row = (ms) => console.log("node " + mode.padEnd(6) + String(n).padStart(8) + ms.toFixed(2).padStart(11) + (ms * 1e6 / n).toFixed(1).padStart(11) + String(rss()).padStart(10) + (((rss() - base) * 1024) / n).toFixed(1).padStart(12));
const opts = (k) => { const o = {}; for (let i = 0; i < k; i++) o["opt" + i] = { type: "string" }; return o; };
const T = (f) => { const t = performance.now(); const r = f(); return [performance.now() - t, r]; };
if (mode === "parse") {
    const options = opts(n);
    const argv = Array.from({ length: n }, (_, i) => "--opt" + (n - 1 - i) + "=" + i);
    const [t, r] = T(() => parseArgs({ args: argv, options, allowPositionals: true }));
    row(t);
    if (Object.keys(r.values).length !== n) throw new Error("mismatch");
} else if (mode === "pos") {
    const options = opts(8);
    const argv = Array.from({ length: n }, (_, i) => (i & 7) === 0 ? "--opt1=5" : "value");
    const [t, r] = T(() => parseArgs({ args: argv, options, allowPositionals: true }));
    row(t);
    if (r.positionals.length !== n - ((n + 7) >> 3)) throw new Error("mismatch");
} else if (mode === "growth") {
    const options = opts(256);
    const argv = Array.from({ length: 32 }, (_, i) => (i & 3) === 0 ? "--opt3=9" : "value");
    const rounds = Number(rs || 20000);
    let first = 0;
    for (let i = 0; i < rounds; i++) { parseArgs({ args: argv, options, allowPositionals: true }); if (i === Math.floor(rounds / 10)) first = rss(); }
    console.log("node growth rounds=" + rounds + " maxrss_after_10pct=" + first + "KB end=" + rss() + "KB delta=" + (rss() - first) + "KB");
} else throw new Error("unknown mode " + mode);

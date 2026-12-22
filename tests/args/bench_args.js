// CPU and memory of dyna:args, one row per process (bench.sh): bench_args.js build|parse|help|comp|pos|growth N [rounds]. RSS is the process peak (sys.memoryUsage().peakRss).
import * as sys from "dyna:sys";
import { Command } from "dyna:args";

const [mode0, ns, rs] = scriptArgs.slice(1);
const mode = mode0 || "smoke";
const n = Number(ns || 1024);
const rss = () => Math.round(sys.memoryUsage().peakRss / 1024);
const base = rss();
const row = (ms) => print("js " + mode.padEnd(7) + String(n).padStart(8) + ms.toFixed(2).padStart(11) + (ms * 1e6 / n).toFixed(1).padStart(11) + String(rss()).padStart(10) + (((rss() - base) * 1024) / n).toFixed(1).padStart(12));
const opts = (k) => Array.from({ length: k }, (_, i) => ({ name: "opt" + i, type: "int", description: "an integer option" }));
const T = (f) => { const t = performance.now(); const r = f(); return [performance.now() - t, r]; };
if (mode === "build") {
    const o = opts(n);
    const b = rss();
    const [t] = T(() => new Command({ name: "bench", options: o }));
    void b;
    row(t);
} else if (mode === "parse" || mode === "help" || mode === "comp") {
    const c = new Command({ name: "bench", options: opts(n) });
    const argv = Array.from({ length: n }, (_, i) => "--opt" + (n - 1 - i) + "=" + i);
    const [t, r] = T(() => mode === "parse" ? c.parse(argv) : mode === "help" ? c.help() : c.completion("bash"));
    row(t);
    if (mode === "parse" && Object.keys(r.options).length !== n) throw new Error("bench parse mismatch");
} else if (mode === "pos") {
    const c = new Command({ name: "bench", options: opts(8), positionals: [{ name: "rest", variadic: true }] });
    const argv = Array.from({ length: n }, (_, i) => (i & 7) === 0 ? "--opt1=5" : "value");
    const [t, r] = T(() => c.parse(argv));
    row(t);
    if (r.positionals.rest.length !== n - ((n + 7) >> 3)) throw new Error("bench pos mismatch");
} else if (mode === "growth") {
    const c = new Command({ name: "bench", options: opts(256), positionals: [{ name: "rest", variadic: true }] });
    const argv = Array.from({ length: 32 }, (_, i) => (i & 3) === 0 ? "--opt3=9" : "value");
    const rounds = Number(rs || 20000);
    let first = 0;
    for (let i = 0; i < rounds; i++) { c.parse(argv); if (i === Math.floor(rounds / 10)) first = rss(); }
    print("js growth  rounds=" + rounds + " peak_rss_after_10pct=" + first + "KB end=" + rss() + "KB delta=" + (rss() - first) + "KB");
} else if (mode === "smoke") {
    for (const k of [16, 256, 4096]) {
        const c = new Command({ name: "bench", options: opts(k), positionals: [{ name: "rest", variadic: true }] });
        const argv = Array.from({ length: k }, (_, i) => "--opt" + (k - 1 - i) + "=" + i);
        const [t, r] = T(() => c.parse(argv));
        if (Object.keys(r.options).length !== k) throw new Error("bench parse mismatch");
        const [th] = T(() => c.help());
        const [tc] = T(() => c.completion("bash"));
        print("smoke " + k + " options: parse " + t.toFixed(2) + " ms, help " + th.toFixed(2) + " ms, completion " + tc.toFixed(2) + " ms");
    }
    const c = new Command({ name: "bench", options: opts(8), positionals: [{ name: "rest", variadic: true }] });
    const argv = Array.from({ length: 65536 }, (_, i) => (i & 7) === 0 ? "--opt1=5" : "value");
    const [t] = T(() => c.parse(argv));
    print("smoke 65536 arguments: parse " + t.toFixed(2) + " ms");
} else throw new Error("unknown mode " + mode);

// Load test of dyna:term.format: `bench_format.js CASE N` prints one line of timing; run under /usr/bin/time for peak RSS.
// Cases: window (40 rows of an N-row virtual table), table, naive (padEnd baseline), wrap, optimal, tree, repeat.
import { format } from "dyna:term";

const [, kind, size] = scriptArgs, n = +size;
const row = (i) => [i, "name-" + i, "ok", "region " + (i % 7), (i * 37) % 1000];
const O = { head: ["id", "name", "state", "region", "ms"], align: ["right", "left", "left", "left", "right"], a11y: false };
const now = () => performance.now();
let out = 0, t0, ms;

function naive(rows) {
    const head = O.head, w = head.map((h) => h.length);
    const cells = rows.map((r) => r.map(String));
    for (const r of cells) for (let j = 0; j < r.length; j++) if (r[j].length > w[j]) w[j] = r[j].length;
    const line = (r) => r.map((c, j) => (O.align[j] === "right" ? c.padStart(w[j]) : c.padEnd(w[j]))).join("  ");
    return [head, ...cells].map(line).join("\n") + "\n";
}
const words = (bytes) => "lorem ipsum dolor sit amet, 日本語 consectetur adipiscing elit sed do. ".repeat(Math.ceil(bytes / 75)).slice(0, bytes);

if (kind === "window") {
    t0 = now();
    for (let k = 0; k < 200; k++) out += format.table({ count: n, row }, { ...O, offset: Math.max(0, Math.floor((n - 40) * k / 199)), limit: 40 }).length;
    ms = (now() - t0) / 200;
} else if (kind === "table" || kind === "naive") {
    const rows = Array.from({ length: n }, (_, i) => row(i));
    t0 = now();
    out = (kind === "table" ? format.table(rows, O) : naive(rows)).length;
    ms = now() - t0;
} else if (kind === "wrap" || kind === "optimal") {
    const text = words(n);
    t0 = now();
    out = format.wrap(text, 80, { algorithm: kind === "wrap" ? "greedy" : "optimal" }).length;
    ms = now() - t0;
} else if (kind === "tree") {
    const root = { label: "root", children: Array.from({ length: Math.ceil(n / 100) }, (_, i) => ({ label: "dir " + i, children: Array.from({ length: 99 }, (_, j) => "file " + j) })) };
    t0 = now();
    out = format.tree(root, { a11y: false }).length;
    ms = now() - t0;
} else {
    const rows = Array.from({ length: 500 }, (_, i) => row(i)), text = words(65536);
    t0 = now();
    for (let k = 0; k < n; k++) {
        out += format.table(rows, O).length + format.wrap(text, 80).length + format.box("x ".repeat(500), { width: 60 }).length;
        new format.ProgressBar({ total: 3, a11y: false }).update(1);
    }
    ms = (now() - t0) / n;
}
print(kind + " n=" + n + " ms=" + ms.toFixed(3) + " out=" + out);

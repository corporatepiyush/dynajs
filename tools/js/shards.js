import * as file from "dyna:file";
import * as sys from "dyna:sys";

export const ENGINE = (() => { const a0 = sys.args()[0]; return a0.includes("/") ? (a0.startsWith("/") ? a0 : sys.cwd() + "/" + a0) : sys.Which(a0) || a0; })();
export const THREADS = Math.max(1, sys.cpuInfo().threads || 1);

export function shardByWeight(items, weight, n) {
    const bins = Array.from({ length: n }, () => ({ w: 0, items: [] }));
    const order = items.map((v, i) => [weight(v), i, v]).sort((x, y) => y[0] - x[0] || x[1] - y[1]);
    for (const [w, , it] of order) { const b = bins.reduce((a, c) => (c.w < a.w ? c : a)); b.items.push(it); b.w += w; }
    return bins.filter((b) => b.items.length).map((b) => b.items);
}

export async function drain(pipe) {
    const parts = [], buf = new Uint8Array(65536);
    for (;;) { const n = await pipe.read(buf); if (n <= 0) break; parts.push(buf.slice(0, n)); }
    let len = 0; for (const p of parts) len += p.length;
    const all = new Uint8Array(len); let o = 0; for (const p of parts) { all.set(p, o); o += p.length; }
    return new TextDecoder().decode(all);
}

export async function runAsync(argv, opts = {}) {
    const p = new sys.Spawn(argv[0], argv.slice(1), { stdin: "ignore", ...opts });
    const [stdout, stderr] = await Promise.all([drain(p.stdout), drain(p.stderr)]);
    const r = await p.wait();
    p.close();
    return { code: r.code === null ? -1 : r.code, stdout, stderr };
}

export async function withTempDir(prefix, fn) {
    const tmp = String(file.makeTempDir(prefix));
    try { return await fn(tmp); } finally { file.removeAll(new file.Path(tmp)); }
}
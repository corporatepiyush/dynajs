// tests/term/bench_tty.js -- dyna:term tty: CPU and memory of the async input path (rule 11). A child engine on a real pty counts decoded events
// (next()) and raw bytes (read()); the parent feeds the pty master. Reported per size N = 64 .. 1M events: child CPU (user+system) per event
// against the in-memory floor keys.parse over the same bytes, wall, peak RSS and bytes per event; a 1 GiB raw stream through read(); five rounds
// of 256K events in one process for the RSS plateau; the restore guard's cost (open + raw + enter + close). Run: ./dynajs tests/term/bench_tty.js
import { start, E, cleanup } from "./tty-lib.js";
import * as sys from "dyna:sys";

const only = sys.getEnv("BENCH_ONLY");
const want = (p) => !only || only === p;
const enc = new TextEncoder();
const BLOCK = "abc" + E + "[<35;10;20M" + E + "[97;5u" + "é";
const BLOCK_EVENTS = 6;
const BLOCK_BYTES = enc.encode(BLOCK).length;
const stamp = () => new Date().toISOString().replace("T", " ").slice(0, 19);
const fmt = (x, w = 9, d = 1) => x.toFixed(d).padStart(w);
const mb = (b) => (b / 1048576).toFixed(1).padStart(7);
const log = (s) => print(s);

const chunk = enc.encode(BLOCK.repeat(Math.floor(60000 / BLOCK_BYTES)));
const chunkEvents = Math.floor(60000 / BLOCK_BYTES) * BLOCK_EVENTS;

async function feed(c, events) {
    let left = events;
    while (left > 0) {
        if (left >= chunkEvents) { await c.send(chunk); left -= chunkEvents; }
        else {
            const blocks = Math.ceil(left / BLOCK_EVENTS);
            await c.send(enc.encode(BLOCK.repeat(blocks)));
            left -= blocks * BLOCK_EVENTS;
        }
    }
}

async function sizeRun(n) {
    const blocks = Math.ceil(n / BLOCK_EVENTS), total = blocks * BLOCK_EVENTS;
    const c = await start(`
const t = tty.open(); t.raw();
const bytes = new TextEncoder().encode(${JSON.stringify(BLOCK)}.repeat(${blocks}));
let floor = 0;
{
    const d = new keys.Decoder({ maxPaste: 1 << 26 });
    const r0 = sys.rusage();
    for (let at = 0; at < bytes.length; at += keys.maxFeedBytes) d.feed(bytes.subarray(at, at + keys.maxFeedBytes));
    d.end(); d.close();
    const r1 = sys.rusage();
    floor = (r1.user - r0.user) + (r1.system - r0.system);
}
const r0 = sys.rusage();
J("ready", 1);
let n = 0;
for (;;) {
    const e = await t.next();
    if (e.done) break;
    if (e.value.type === "key" && e.value.key === "q") break;
    n++;
}
const r1 = sys.rusage();
J("res", { n, cpu: (r1.user - r0.user) + (r1.system - r0.system), floor, rss: r1.maxrss, rss0: r0.maxrss });
t.close();
`);
    try {
        await c.json("ready");
        const t0 = Date.now();
        await feed(c, total);
        await c.send("q");
        const r = await c.json("res", 120000);
        const wall = Date.now() - t0;
        await c.exit();
        return { n: total, got: r.n, cpu: r.cpu, floor: r.floor, rss: r.rss, rss0: r.rss0, wall };
    } finally { await c.finish(); }
}

if (want("sweep")) {
    log(stamp() + " START bench_tty sweep (events: 'abc', SGR mouse, kitty key, utf-8 key; " + BLOCK_BYTES + " bytes per " + BLOCK_EVENTS + " events)");
    log("        N   events/s     ns/event  floor ns/ev  overhead   wall ms  peakRSS MB  bytes/event(RSS growth)");
    for (const n of [64, 512, 4096, 16384, 262144, 1048576]) {
        const r = await sizeRun(n);
        const nsEv = (r.cpu * 1e9) / r.got, floorNs = (r.floor * 1e9) / r.got;
        log(String(r.n).padStart(9) + fmt(r.got / Math.max(1e-9, r.cpu), 11, 0) + fmt(nsEv, 13, 0) + fmt(floorNs, 12, 0) + fmt(nsEv / Math.max(1, floorNs), 9, 2) + "x" + fmt(r.wall, 9, 0) + mb(r.rss) + fmt((r.rss - r.rss0) / r.got, 14, 1) + (r.got === r.n - 0 || r.got >= r.n - BLOCK_EVENTS ? "" : "  MISSING EVENTS " + r.got));
    }
    log(stamp() + " END sweep");
}

if (want("stream")) {
    const GIB = Number(sys.getEnv("BENCH_STREAM_MIB") || 1024) * 1048576;
    log(stamp() + " START bench_tty stream: " + GIB / 1048576 + " MiB through read() into a 256 KiB buffer (floor: cat on the same pty, see report)");
    const c = await start(`
const t = tty.open(); t.raw();
const buf = new Uint8Array(262144);
J("ready", 1);
const r0 = sys.rusage();
let total = 0, last = 0;
while (total < ${GIB}) { const n = await t.read(buf); if (n === 0) break; total += n; for (let i = 0; i < n; i++) if (buf[i] === 0x51) last++; }
const r1 = sys.rusage();
J("res", { total, q: last, cpu: (r1.user - r0.user) + (r1.system - r0.system), rss: r1.maxrss, rss0: r0.maxrss });
t.close();
`);
    try {
        await c.json("ready");
        const blk = new Uint8Array(1 << 20).fill(0x61);
        const t0 = Date.now();
        for (let i = 0; i < GIB / blk.length; i++) await c.send(blk);
        const r = await c.json("res", 300000);
        const wall = (Date.now() - t0) / 1000;
        await c.exit();
        log("   bytes " + r.total + "  wall " + wall.toFixed(2) + " s  " + (r.total / 1048576 / wall).toFixed(0) + " MB/s  child cpu " + r.cpu.toFixed(2) + " s (" + ((r.cpu * 1e9) / r.total).toFixed(2) + " ns/byte incl. a JS byte scan)  peak RSS " + mb(r.rss) + " MB (start " + mb(r.rss0) + " MB)");
    } finally { await c.finish(); }
    log(stamp() + " END stream");
}

if (want("growth")) {
    log(stamp() + " START bench_tty growth: 5 rounds of 262144 events in one process");
    const blocks = Math.ceil(262144 / BLOCK_EVENTS);
    const c = await start(`
const t = tty.open(); t.raw();
J("ready", 1);
for (let round = 0; round < 5; round++) {
    let n = 0;
    for (;;) { const e = await t.next(); if (e.value.type === "key" && e.value.key === "q") break; n++; }
    gc();
    J("round", { n, rss: sys.rusage().maxrss, native: sys.memoryUsage().nativeSize });
}
t.close();
`, { flags: ["--test-hooks"] });
    try {
        await c.json("ready");
        for (let round = 0; round < 5; round++) {
            await feed(c, blocks * BLOCK_EVENTS);
            await c.send("q");
            const r = await c.json("round", 120000);
            log("   round " + (round + 1) + "  events " + r.n + "  peak RSS " + mb(r.rss) + " MB  native " + r.native + " B");
        }
        await c.exit();
    } finally { await c.finish(); }
    log(stamp() + " END growth");
}

if (want("open")) {
    log(stamp() + " START bench_tty open: open + raw + enter(alt, paste, mouse, kitty) + close, guardian on and off");
    for (const guardian of [true, false]) {
        const c = await start(`
const N = 200;
const t0 = performance.now(), r0 = sys.rusage();
for (let i = 0; i < N; i++) { const t = tty.open({ guardian: ${guardian} }); t.raw(); await t.enter(["alt", "paste", "mouse", "kitty"]); t.close(); }
const r1 = sys.rusage();
J("res", { ms: (performance.now() - t0) / N, cpu: ((r1.user - r0.user) + (r1.system - r0.system)) * 1000 / N, rss: r1.maxrss });
`, { read: true });
        try {
            const r = await c.json("res", 120000);
            await c.exit();
            log("   guardian " + String(guardian).padEnd(5) + "  " + r.ms.toFixed(2) + " ms per cycle  cpu " + r.cpu.toFixed(2) + " ms  peak RSS " + mb(r.rss) + " MB");
        } finally { await c.finish(); }
    }
    log(stamp() + " END open");
}

cleanup();

// covers: dyna:pty.spawn dyna:pty.Pty
// dyna:pty load and memory: (1) throughput of N MiB through cat in raw mode with CPU of this process per MiB and peak RSS,
// (2) 1..256 concurrent ptys (each echoing 4 KiB): spawn+echo+close wall, CPU and RSS per pty, (3) leak plateau over repeated
// rounds (RSS and fd count after each), (4) spawn latency. Each configuration runs in its own engine process so peak RSS is
// its own. Usage: ./dynajs tests/bench/bench_pty.js            the default table
//                 BENCH_PTY_MB=1024 ./dynajs tests/bench/bench_pty.js   adds a 1 GiB pass
// macOS caps ptys at kern.tty.ptmx_max (511) system-wide and its tty buffer is 1 KiB, so the sweep stops at 256 and
// throughput is bounded by the line discipline, not by dyna:pty (the C floor is printed by BENCH_PTY_FLOOR=1 tmp programs in the report).
import * as sys from "dyna:sys";
import { Exec } from "dyna:sys";
import * as file from "dyna:file";

const a = scriptArgs.slice(1);
const BIN = sys.args()[0];
const SELF = scriptArgs[0];
const mb = (n) => (n / 1048576).toFixed(1);

async function throughput(totalMiB) {
    const { spawn } = await import("dyna:pty");
    const p = await spawn("cat", { raw: true, maxBuffer: 1 << 20 });
    const total = totalMiB * 1048576, chunk = 16384;
    const src = new Uint8Array(chunk);
    for (let i = 0; i < chunk; i++) src[i] = (i * 131 + 7) & 255;
    const c0 = sys.cpuUsage(), t0 = performance.now();
    let sent = 0, got = 0, sum = 0;
    const writer = (async () => { while (sent < total) { await p.write(src); sent += chunk; } })();
    const buf = new Uint8Array(65536);
    while (got < total) { const n = await p.read(buf); if (!n) break; got += n; sum = (sum + buf[0] + buf[n - 1]) | 0; }
    await writer;
    const wall = (performance.now() - t0) / 1000, c1 = sys.cpuUsage();
    await p.close();
    const cpu = c1.user + c1.system - c0.user - c0.system;
    print(`throughput\tMiB=${totalMiB}\twall_s=${wall.toFixed(2)}\tMiB_s=${(totalMiB / wall).toFixed(1)}\tcpu_s=${cpu.toFixed(2)}\tcpu_ms_per_MiB=${(cpu * 1000 / totalMiB).toFixed(1)}\tpeak_rss_MiB=${mb(sys.rusage().maxrss)}\tok=${got === total}`);
}

async function conc(n) {
    const { spawn } = await import("dyna:pty");
    const rss0 = sys.rusage().maxrss, c0 = sys.cpuUsage(), t0 = performance.now();
    const ps = [];
    for (let i = 0; i < n; i++) ps.push(spawn("cat", { raw: true }));
    const live = await Promise.all(ps);
    const tSpawn = performance.now() - t0;
    const data = new Uint8Array(4096).fill(97);
    await Promise.all(live.map((p) => p.write(data)));
    const bufs = live.map(() => new Uint8Array(4096));
    await Promise.all(live.map(async (p, i) => { let g = 0; while (g < 4096) { const k = await p.read(bufs[i].subarray(g)); if (!k) break; g += k; } }));
    const tEcho = performance.now() - t0;
    const rssLive = sys.rusage().maxrss;
    await Promise.all(live.map((p) => p.close()));
    const wall = performance.now() - t0, c1 = sys.cpuUsage();
    const cpu = c1.user + c1.system - c0.user - c0.system;
    print(`conc\tN=${n}\tspawn_ms=${tSpawn.toFixed(0)}\tspawn_ms_each=${(tSpawn / n).toFixed(2)}\techo_ms=${tEcho.toFixed(0)}\ttotal_ms=${wall.toFixed(0)}\tcpu_ms_per_pty=${(cpu * 1000 / n).toFixed(2)}\tpeak_rss_MiB=${mb(sys.rusage().maxrss)}\trss_bytes_per_pty=${Math.round((rssLive - rss0) / n)}`);
}

async function leak(rounds, per) {
    const { spawn } = await import("dyna:pty");
    const out = [];
    for (let r = 0; r < rounds; r++) {
        const c0 = sys.cpuUsage(), t0 = performance.now();
        for (let i = 0; i < per; i++) {
            const p = await spawn("sh", { args: ["-c", "echo hi"], raw: true });
            const b = new Uint8Array(16);
            await p.read(b);
            await p.close();
        }
        const wall = performance.now() - t0, c1 = sys.cpuUsage();
        out.push(`r${r + 1}:rss=${mb(sys.rusage().maxrss)}M,fds=${file.readDir("/dev/fd").length},ms=${(wall / per).toFixed(2)},cpu_ms=${((c1.user + c1.system - c0.user - c0.system) * 1000 / per).toFixed(2)}`);
    }
    print(`leak\tper_round=${per}\t${out.join("\t")}`);
}

if (a[0] === "throughput") await throughput(+a[1]);
else if (a[0] === "conc") await conc(+a[1]);
else if (a[0] === "leak") await leak(+a[1], +a[2]);
else {
    const run = (...x) => { const r = Exec(BIN, [SELF, ...x], { timeoutMs: 600000 }); print(String(r.stdout).trim() || ("FAILED " + x.join(" ") + " " + String(r.stderr).slice(0, 300))); };
    print("# dyna:pty bench (one engine process per row)");
    for (const m of [1, 16, 64]) run("throughput", String(m));
    if (sys.getEnv("BENCH_PTY_MB")) run("throughput", sys.getEnv("BENCH_PTY_MB"));
    for (const n of [1, 4, 16, 64, 128, 256]) run("conc", String(n));
    run("leak", "6", "100");
}

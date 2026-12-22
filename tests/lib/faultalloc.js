// tests/lib/faultalloc.js -- run a dynajs child under the libc allocation fault interposer (tools/fault-interpose.c) and sweep "the Nth
// libc malloc/calloc/realloc/strdup/strndup/posix_memalign/aligned_alloc fails" over a script, so the OOM paths of C code that allocates
// through libc (the engine allocator hook in tests/lib/dyn-oomrt.h does not reach it) run deterministically and can be mutation-proven.
//
//   import { available, run, sweep, arm, disarm } from "../lib/faultalloc.js";
//   const why = available();            // null, or the reason to skip (no compiler, sanitizer engine, unsupported host)
//   const r = run("tests/x/child.js", { nth: 3, only: "strdup" });   // {code, signal, stdout, stderr, timedOut, calls, injected, live}
//   const s = await sweep("tests/x/child.js", { only: "realloc" });  // count run, then every n in 1..calls, in parallel
//   // s = { calls, base, runs: [{ n, ...result }], bad: [{ n, why }] }; bad is empty when no run crashed, hung or ended unclean.
//
// The child calls arm() right before the code under test and disarm() after it (they are getEnv markers the interposer watches), so
// engine start-up and the test's own set-up never count; only that window does. Options: nth (0 = count only), skip, only (function
// list, "realloc" or "malloc,strdup"), sticky, args, env, timeoutMs (default 60000), accept (exit codes that are clean, default [0, 1]),
// check(result, n) returning a string for an extra violation, jobs (default 4, DYN_FAULT_JOBS), maxN. A clean run never has a signal,
// never times out, and with exit code 1 prints a JS error (Error/out of memory) rather than dying silently.
import * as sys from "dyna:sys";
import * as file from "dyna:file";

export const arm = () => { sys.getEnv("##FAULT-ARM##"); };
export const disarm = () => { sys.getEnv("##FAULT-OFF##"); };

const BIN = () => String(sys.args()[0]);
let libPath;
let buildErr = null;

function buildLib() {
    if (libPath !== undefined) return libPath;
    libPath = null;
    const r = sys.exec("sh", ["tools/fault-interpose.sh"], { extendEnv: true, timeoutMs: 120000 });
    if (r.code === 0) libPath = String(r.stdout).trim().split("\n").pop();
    else buildErr = String(r.stderr || r.stdout).slice(0, 400);
    return libPath;
}

export function available() {
    if (sys.getEnv("DYNA_SAN") === "1" || /(^|\/)\.obj-san\//.test(BIN())) return "the sanitizer engine owns the malloc family, so the interposer cannot see its allocations";
    const os = sys.platform ? sys.platform() : "";
    if (os && !/darwin|linux/i.test(String(os))) return "libc interposition is built for macOS and Linux only";
    if (!file.exists("tools/fault-interpose.sh")) return "tools/fault-interpose.sh not found (run from the repo root)";
    if (buildLib()) return null;
    if (!sys.which("cc") && !sys.which("clang") && !sys.which("gcc")) return "no C compiler to build tools/fault-interpose.c";
    throw new Error("tools/fault-interpose.sh failed although a C compiler exists: " + buildErr);
}

function envFor(o) {
    const lib = buildLib();
    const e = {};
    e[sys.platform && /darwin/i.test(String(sys.platform())) ? "DYLD_INSERT_LIBRARIES" : "LD_PRELOAD"] = lib;
    e.DYN_FAULT_NTH = String(o.nth || 0);
    e.DYN_FAULT_SKIP = String(o.skip || 0);
    e.DYN_FAULT_WINDOW = o.window === false ? "0" : "1";
    e.DYN_FAULT_REPORT = "1";
    if (o.only) e.DYN_FAULT_ONLY = o.only;
    if (o.sticky) e.DYN_FAULT_STICKY = "1";
    e.MallocScribble = "1";
    e.MallocPreScribble = "1";
    e.MALLOC_PERTURB_ = "165";
    return Object.assign(e, o.env || {});
}

function finish(o, code, signal, stdout, stderr, timedOut) {
    let calls = 0, injected = 0, live = 0;
    const m = /^FAULTPROBE calls=(\d+) injected=(\d+) live=(-?\d+)\r?\n/m.exec(stderr);
    if (m) { calls = +m[1]; injected = +m[2]; live = +m[3]; stderr = stderr.replace(m[0], ""); }
    return { code, signal, stdout, stderr, timedOut, calls, injected, live, reported: !!m };
}

export function run(script, o = {}) {
    const r = sys.exec(BIN(), [script, ...(o.args || [])], { env: envFor(o), extendEnv: true, timeoutMs: o.timeoutMs || 60000, stdin: "ignore" });
    return finish(o, r.code, r.signal, String(r.stdout), String(r.stderr), r.timedOut);
}

async function drain(stream) {
    const dec = new TextDecoder();
    let s = "";
    for await (const c of stream) s += dec.decode(c, { stream: true });
    return s + dec.decode();
}

export async function runAsync(script, o = {}) {
    const p = new sys.Spawn(BIN(), [script, ...(o.args || [])], { env: envFor(o), extendEnv: true, timeoutMs: o.timeoutMs || 60000, stdin: "ignore" });
    const [out, err, w] = await Promise.all([drain(p.stdout), drain(p.stderr), p.wait()]);
    p.close();
    return finish(o, w.code, w.signal, out, err, w.timedOut);
}

export function violation(r, accept = [0, 1]) {
    if (r.signal) return "killed by " + r.signal + ": " + (r.stderr + r.stdout).slice(-300);
    if (r.timedOut) return "hung (timed out)";
    if (!accept.includes(r.code)) return "exit code " + r.code + ": " + (r.stderr + r.stdout).slice(-300);
    if (r.code !== 0 && !/Error|error|memory|ENOMEM/.test(r.stderr + r.stdout)) return "exit " + r.code + " with no error text";
    return null;
}

export async function sweep(script, o = {}) {
    const base = await runAsync(script, Object.assign({}, o, { nth: 0 }));
    const bad = [];
    if (base.code !== 0 || base.signal || !base.reported) {
        bad.push({ n: 0, why: "the count run (no fault) must exit 0 and report: " + (base.signal || base.code) + " " + (base.stderr + base.stdout).slice(-300) });
        return { calls: 0, base, runs: [], bad };
    }
    const total = Math.min(base.calls, o.maxN || base.calls);
    const jobs = +(sys.getEnv("DYN_FAULT_JOBS") || o.jobs || 4);
    const runs = new Array(total);
    let next = 1;
    const worker = async () => {
        for (;;) {
            const n = next++;
            if (n > total) return;
            const r = await runAsync(script, Object.assign({}, o, { nth: n }));
            r.n = n;
            runs[n - 1] = r;
            let why = violation(r, o.accept || [0, 1]);
            if (!why && o.check) why = o.check(r, n) || null;
            if (why) bad.push({ n, why });
        }
    };
    await Promise.all(Array.from({ length: Math.min(jobs, total) }, worker));
    bad.sort((a, b) => a.n - b.n);
    return { calls: base.calls, base, runs, bad };
}

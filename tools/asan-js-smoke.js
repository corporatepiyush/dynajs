// tools/asan-js-smoke.js: fast parallel ASan+UBSan JS smoke tier across every module test directory.
// Usage: ./dynajs tools/asan-js-smoke.js [-j N] [--timeout SEC] [--bin PATH] [--per-module N] --filter MODS [--verbose]
import * as sys from "dyna:sys";
import * as file from "dyna:file";
import * as posix from "dyna:posix";
import { Command } from "dyna:args";
import { monotonicNano } from "dyna:time";
import { readOrNull } from "../tests/lib/sysio.js";

const { Path } = file;
const SELF = new Path(scriptArgs[0]);
const ROOT = (SELF.isAbsolute ? SELF : Path.cwd().join(scriptArgs[0])).toString().replace(/\/tools\/asan-js-smoke\.js$/, "");
sys.chDir(ROOT);

const EXCLUDED_DIRS = new Set([
    "lib", "ctest", "ref", "corpus", "interop", "blackbox",
    "agent", "sdl", "ui", "raylib", "uring",
]);

const SLOW_NAME_RE = /(?:^|_)(?:soak|bench|perf|stress|large|leak|fuzz|load|scale|marathon|oom|dos|slow|live)(?:_|\.)/i;
const HELPER_RE = /_(?:child|worker|module)\.js$/;
const SLOW_SUITES = new Set([
    "tests/mathx/test_mathx_fn_spec.js",
    "tests/ml/test_ml_fn_spec.js",
    "tests/dataframe/test_dataframe_fn_spec.js",
]);

const cli = new Command({
    name: "asan-js-smoke",
    description: "run a fast parallel ASan+UBSan JS smoke tier across every module test dir",
    options: [
        { name: "jobs", short: "j", type: "int", placeholder: "N", description: "parallel worker count (default min(8, cpus))" },
        { name: "timeout", type: "int", placeholder: "SEC", description: "per-suite timeout in seconds (default 30)" },
        { name: "bin", type: "string", placeholder: "PATH", description: "sanitizer binary path (default .obj-san/dynajs)" },
        { name: "per-module", type: "int", placeholder: "N", description: "suites to pick per module dir (1 or 2, default 2)" },
        { name: "filter", type: "string", placeholder: "MODS", description: "comma-separated module directory names to run" },
        { name: "verbose", short: "v", description: "print per-suite details and failure tails" },
    ],
});
const parsed = cli.parse();
if (parsed.action === "help") {
    print(cli.help());
    sys.exit(0);
}
const opts = parsed.options;
const cpus = (sys.cpuInfo && sys.cpuInfo().threads) ? sys.cpuInfo().threads : 4;
const JOBS = Math.max(1, Math.floor(opts.jobs || Math.min(8, cpus)));
const TIMEOUT_SEC = Math.max(1, Math.floor(opts.timeout || 30));
const BIN = opts.bin || ".obj-san/dynajs";
const PER_MODULE = Math.max(1, Math.min(2, Math.floor(opts["per-module"] || 2)));
const FILTER = opts.filter ? new Set(opts.filter.split(",").map((s) => s.trim()).filter(Boolean)) : null;
if (!FILTER || FILTER.has("all")) { print("asan-js-smoke: name the module directories with --filter a,b; there is no run-everything mode"); sys.exit(2); }
const VERBOSE = !!opts.verbose;

try {
    const st = file.stat(BIN);
    if ((st.mode & posix.S_IFMT) !== posix.S_IFREG) throw new Error("not a regular file");
} catch (e) {
    print(`asan-js-smoke: binary not found: ${BIN} (build with ./build.sh san)`);
    sys.exit(2);
}

const knownUnrun = new Set(
    (readOrNull("tests/known-unrun.txt") || "")
        .split("\n")
        .map((l) => l.trim())
        .filter((l) => l && !l.startsWith("#"))
        .map((l) => l.split("\t")[0])
);

function parseHeader(text) {
    const head = text.split("\n", 15).join("\n");
    const tm = /^\/\/[ \t]*timeout:[ \t]*(\d+)/m.exec(head);
    const solo = /^\/\/[ \t]*solo:/m.test(head);
    const fl = /^\/\/[ \t]*flags:[ \t]*(.+)$/m.exec(head);
    const flags = fl ? fl[1].trim().split(/\s+/).filter(Boolean) : [];
    const needsService = /\b(DYNA_TEST_SERVICES|DYNA_INTEROP_RUN|postgres|redis-server|sshd|minio)\b/i.test(head);
    return {
        timeout: tm ? Number(tm[1]) : 0,
        solo,
        flags,
        needsService,
    };
}

function discoverModules() {
    const dirs = [];
    for (const ent of file.readDir("tests")) {
        const name = typeof ent === "string" ? ent : ent.name;
        if (!name || name.startsWith(".") || EXCLUDED_DIRS.has(name)) continue;
        if (FILTER && !FILTER.has(name)) continue;
        const full = `tests/${name}`;
        try {
            if ((file.stat(full).mode & posix.S_IFMT) !== posix.S_IFDIR) continue;
        } catch (e) {
            continue;
        }
        dirs.push(name);
    }
    dirs.sort();
    return dirs;
}

function pickSuitesForModule(mod) {
    const dir = `tests/${mod}`;
    const candidates = [];
    for (const ent of file.readDir(dir)) {
        const name = typeof ent === "string" ? ent : ent.name;
        if (!name || !name.startsWith("test_") || !name.endsWith(".js")) continue;
        if (HELPER_RE.test(name)) continue;
        const rel = `${dir}/${name}`;
        if (knownUnrun.has(rel) || SLOW_SUITES.has(rel)) continue;
        if (SLOW_NAME_RE.test(name)) continue;
        const text = readOrNull(rel);
        if (text === null) continue;
        const hdr = parseHeader(text);
        if (hdr.timeout > 60 || hdr.solo) continue;
        const isInputs = name.endsWith("_inputs.js");
        candidates.push({
            mod,
            path: rel,
            name,
            size: text.length,
            isInputs,
            flags: hdr.flags,
        });
    }
    if (!candidates.length) return [];

    const inputs = candidates.filter((c) => c.isInputs).sort((a, b) => a.size - b.size);
    const others = candidates.filter((c) => !c.isInputs).sort((a, b) => a.size - b.size);

    const picked = [];
    if (inputs.length) picked.push(inputs[0]);
    for (const c of others) {
        if (picked.length >= PER_MODULE) break;
        picked.push(c);
    }
    for (const c of inputs.slice(1)) {
        if (picked.length >= PER_MODULE) break;
        picked.push(c);
    }
    return picked;
}

const modules = discoverModules();
const tasks = [];
const moduleOrder = [];
for (const mod of modules) {
    const picked = pickSuitesForModule(mod);
    if (!picked.length) continue;
    moduleOrder.push(mod);
    for (const s of picked) tasks.push(s);
}

if (!tasks.length) {
    print("asan-js-smoke: no suites selected");
    sys.exit(2);
}

const isLinux = sys.platform() === "linux";
const asanBase = isLinux ? "detect_leaks=1:halt_on_error=1" : "detect_leaks=0:halt_on_error=1";
const hasSupp = readOrNull("tests/asan_suppressions.txt") !== null;
const asanOpts = (isLinux && hasSupp) ? `${asanBase}:suppressions=tests/asan_suppressions.txt` : asanBase;
const ubsanOpts = "print_stacktrace=1:halt_on_error=1";

const scratchRoot = `.agent-work/as${sys.pid()}`;
file.makeDir(new Path(scratchRoot), { recursive: true });

async function drain(pipe) {
    const chunks = [];
    let total = 0;
    for await (const c of pipe) {
        chunks.push(c);
        total += c.length;
    }
    const out = new Uint8Array(total);
    let off = 0;
    for (const c of chunks) {
        out.set(c, off);
        off += c.length;
    }
    return new TextDecoder().decode(out);
}

function hasSanitizerError(text) {
    return /ERROR: (?:AddressSanitizer|LeakSanitizer)|runtime error:|UndefinedBehaviorSanitizer|SUMMARY: (?:AddressSanitizer|UndefinedBehaviorSanitizer|LeakSanitizer)/.test(text);
}

async function runSuite(task, idx) {
    const tmpDir = `${scratchRoot}/${idx}`;
    file.makeDir(new Path(tmpDir), { recursive: true });
    const argv = ["--test-hooks"];
    for (const f of task.flags) {
        if (!argv.includes(f)) argv.push(f);
    }
    argv.push(task.path);

    const t0 = monotonicNano();
    let code = -1;
    let signal = null;
    let timedOut = false;
    let output = "";
    try {
        const proc = new sys.Spawn(BIN, argv, {
            stdin: "ignore",
            stdout: "pipe",
            stderr: "pipe",
            timeoutMs: TIMEOUT_SEC * 1000,
            env: {
                ASAN_OPTIONS: asanOpts,
                UBSAN_OPTIONS: ubsanOpts,
                LSAN_OPTIONS: hasSupp ? "suppressions=tests/asan_suppressions.txt" : "",
                DYNA_SAN: "1",
                TMPDIR: `${ROOT}/${tmpDir}`,
            },
            extendEnv: true,
        });
        const [out, err] = await Promise.all([drain(proc.stdout), drain(proc.stderr)]);
        const res = await proc.wait();
        proc.close();
        code = res.code;
        signal = res.signal;
        timedOut = !!res.timedOut;
        output = out + (err ? (out && !out.endsWith("\n") ? "\n" : "") + err : "");
    } catch (e) {
        output = String(e && e.stack || e);
    } finally {
        try { file.remove(new Path(tmpDir), { recursive: true }); } catch (e) {}
    }
    const secs = Number(monotonicNano() - t0) / 1e9;
    const sanCrash = hasSanitizerError(output);
    const pass = !timedOut && !sanCrash && code === 0 && signal === null;
    return {
        ...task,
        pass,
        code,
        signal,
        timedOut,
        sanCrash,
        secs,
        output,
    };
}

const tAll = monotonicNano();
print(`asan-js-smoke: ${tasks.length} suites across ${moduleOrder.length} modules (-j ${JOBS}, timeout ${TIMEOUT_SEC}s, bin ${BIN})`);

const results = new Array(tasks.length);
let nextIdx = 0;

async function worker() {
    while (true) {
        const i = nextIdx++;
        if (i >= tasks.length) return;
        results[i] = await runSuite(tasks[i], i);
    }
}

await Promise.all(Array.from({ length: Math.min(JOBS, tasks.length) }, () => worker()));

try { file.remove(new Path(scratchRoot), { recursive: true }); } catch (e) {}

const totalSecs = Number(monotonicNano() - tAll) / 1e9;

const byMod = new Map();
for (const mod of moduleOrder) byMod.set(mod, []);
for (const r of results) byMod.get(r.mod).push(r);

print("");
print(`${"MODULE".padEnd(16)} ${"STATUS".padEnd(8)} ${"SUITES".padEnd(8)} ${"TIME".padStart(7)}  FILES`);
print("-".repeat(78));

let passedMods = 0;
const failures = [];

for (const mod of moduleOrder) {
    const list = byMod.get(mod);
    const modPass = list.every((r) => r.pass);
    if (modPass) passedMods++;
    const modSecs = list.reduce((a, r) => a + r.secs, 0);
    const okCount = list.filter((r) => r.pass).length;
    const status = modPass ? "PASS" : (list.some((r) => r.sanCrash) ? "SAN!" : list.some((r) => r.timedOut) ? "TIMEOUT" : "FAIL");
    const files = list.map((r) => r.name.replace(/^test_/, "").replace(/\.js$/, "")).join(", ");
    print(`${mod.padEnd(16)} ${status.padEnd(8)} ${(okCount + "/" + list.length).padEnd(8)} ${(modSecs.toFixed(2) + "s").padStart(7)}  ${files}`);
    for (const r of list) {
        if (!r.pass) failures.push(r);
    }
}

if (failures.length) {
    print("");
    print(`=== ${failures.length} FAILED SUITE(S) ===`);
    for (const f of failures) {
        const reason = f.sanCrash ? "ASan/UBSan error" : f.timedOut ? `timeout (${TIMEOUT_SEC}s)` : f.signal ? `signal ${f.signal}` : `exit ${f.code}`;
        print(`\nFAIL ${f.path} (${reason}, ${f.secs.toFixed(2)}s):`);
        const lines = f.output.trimEnd().split("\n");
        const tail = VERBOSE ? lines.slice(-40) : lines.slice(-12);
        for (const l of tail) print("  " + l);
    }
}

print("");
print(`asan-js-smoke: ${passedMods}/${moduleOrder.length} modules passed (${results.filter((r) => r.pass).length}/${results.length} suites) in ${totalSecs.toFixed(1)}s`);
sys.exit(failures.length ? 1 : 0);

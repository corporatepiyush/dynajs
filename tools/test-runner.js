// tools/test-runner.js -- pinpoint parallel test runner powered by dyna:test.runParallel
// Usage: ./dynajs tools/test-runner.js [--target <spec>] [--module <m>] [--class <c>] [--fn <f>] [--san] [--changed] [--list-targets] [paths...]
import { runParallel } from "dyna:test";
import * as file from "dyna:file";
import * as sys from "dyna:sys";

const OPTIONAL_DIRS = new Set(["agent", "lib", "fv", "raylib", "sdl", "ui", "uring", "ctest", "ds-standalone", "runner-selftest", "corpus", "ref", "probes", "proof", "blackbox"]);

function printHelp() {
    print([
        "Usage: ./dynajs tools/test-runner.js [OPTIONS] [paths...]",
        "",
        "Pinpoint parallel test runner powered by dyna:test.runParallel.",
        "",
        "Options:",
        "  --target <spec>       Run target(s), e.g. dyna:http#SSEParser.feed (repeatable)",
        "  --module <name>       Filter by module name (e.g. dyna:csv or csv)",
        "  --class <name>        Filter by class/describe scope",
        "  --fn <name>           Filter by function/method scope",
        "  --case <substr>       Filter by test case name substring",
        "  --tag <name>          Filter by test tag",
        "  --changed             Run tests for modules modified in git working tree",
        "  --list-targets        Print matching targets as JSONL and exit",
        "  --san                 Run against .obj-san/dynajs (ASan+UBSan)",
        "  --bin <path>          Path to dynajs binary (default: $DYNAJS or ./dynajs)",
        "  -j, --jobs <N>        Worker concurrency (default: CPU count)",
        "  --timeout-ms <ms>     Per-file timeout in ms (default: 60000)",
        "  --repeat <N>          Repeat each selected test file N times",
        "  --seed <int>          Override property-test PRNG seed",
        "  --reporter <mode>     Reporter: tap, dot, or json",
        "  --bail                Stop scheduling new tests after first failure",
        "  --json                Print summary JSON line",
        "  --verbose             Print PASS lines with wall/CPU/RSS metrics",
        "  -h, --help            Print this help message",
    ].join("\n"));
}

function parseArgs(argv) {
    const o = {
        targets: [], mod: null, cls: null, fn: null, kase: null, tag: null,
        jobs: 0, timeoutMs: 60000, bail: false, repeat: 1, seed: null,
        reporter: null, listTargets: false, changed: false, json: false,
        verbose: false, help: false,
        bin: sys.getEnv("DYNAJS") || "./dynajs",
        paths: [],
    };
    for (let i = 0; i < argv.length; i++) {
        const a = String(argv[i]);
        if (a === "-h" || a === "--help") o.help = true;
        else if (a === "--san") o.bin = ".obj-san/dynajs";
        else if (a === "--target" && i + 1 < argv.length) o.targets.push(String(argv[++i]));
        else if (a.startsWith("--target=")) o.targets.push(a.slice(9));
        else if (a === "--module" && i + 1 < argv.length) o.mod = String(argv[++i]);
        else if (a.startsWith("--module=")) o.mod = a.slice(9);
        else if (a === "--class" && i + 1 < argv.length) o.cls = String(argv[++i]);
        else if (a.startsWith("--class=")) o.cls = a.slice(8);
        else if (a === "--fn" && i + 1 < argv.length) o.fn = String(argv[++i]);
        else if (a.startsWith("--fn=")) o.fn = a.slice(5);
        else if (a === "--case" && i + 1 < argv.length) o.kase = String(argv[++i]);
        else if (a.startsWith("--case=")) o.kase = a.slice(7);
        else if (a === "--tag" && i + 1 < argv.length) o.tag = String(argv[++i]);
        else if (a.startsWith("--tag=")) o.tag = a.slice(6);
        else if (a === "--reporter" && i + 1 < argv.length) o.reporter = String(argv[++i]);
        else if (a.startsWith("--reporter=")) o.reporter = a.slice(11);
        else if ((a === "-j" || a === "--jobs") && i + 1 < argv.length) o.jobs = Number(argv[++i]);
        else if (a.startsWith("--jobs=")) o.jobs = Number(a.slice(7));
        else if (a === "--timeout-ms" && i + 1 < argv.length) o.timeoutMs = Number(argv[++i]);
        else if (a === "--repeat" && i + 1 < argv.length) o.repeat = Math.max(1, Number(argv[++i]));
        else if (a === "--seed" && i + 1 < argv.length) o.seed = String(argv[++i]);
        else if (a.startsWith("--seed=")) o.seed = a.slice(7);
        else if (a === "--bin" && i + 1 < argv.length) o.bin = String(argv[++i]);
        else if (a === "--bail") o.bail = true;
        else if (a === "--list-targets") o.listTargets = true;
        else if (a === "--changed") o.changed = true;
        else if (a === "--json") o.json = true;
        else if (a === "--verbose") o.verbose = true;
        else if (!a.startsWith("-")) o.paths.push(a);
    }
    return o;
}

function modToDir(name) {
    const shortMod = name.replace(/^dyna:/, "");
    if (shortMod === "hash") return "tests/crypto";
    return "tests/" + shortMod;
}

function collectTestFiles(roots) {
    const out = [];
    const walk = (raw) => {
        const p = raw.replace(/\/+$/, "");
        let st;
        try { st = file.stat(p); } catch { return; }
        if (st.isFile) {
            if (/test_[^/]*\.js$/.test(p)) out.push(p);
            return;
        }
        if (!st.isDir) return;
        for (const ent of file.readDir(p)) {
            if (p === "tests" && OPTIONAL_DIRS.has(ent.name)) continue;
            if (ent.name === "agent" || ent.name === "lib" || ent.name === "fv") continue;
            walk(p + "/" + ent.name);
        }
    };
    for (const r of roots) walk(r);
    return out.sort();
}

function detectChangedModules() {
    const r = sys.exec("git", ["status", "--porcelain"], { timeoutMs: 10000 });
    const mods = new Set();
    for (const line of String(r.stdout || "").split("\n")) {
        const p = line.slice(3).trim();
        let m = /^src\/modules\/([^/]+)\//.exec(p);
        if (m) mods.add(m[1]);
        m = /^tests\/([^/]+)\//.exec(p);
        if (m && m[1] !== "lib" && m[1] !== "api") mods.add(m[1]);
    }
    return [...mods];
}

function inspectHeader(path) {
    const src = file.readFile(path);
    const isDynaTest = /from\s+["']dyna:test["']/.test(src);
    const solo = /\/\/\s*solo:/.test(src);
    const net = /\/\/\s*(net|db):/.test(src);
    const testHooks = /\/\/\s*flags:[^\n]*--test-hooks/.test(src);
    return { isDynaTest, isolation: solo ? "solo" : (net ? "net" : "parallel"), testHooks };
}

const cfg = parseArgs((globalThis.scriptArgs || []).slice(1));
if (cfg.help) {
    printHelp();
    sys.exit(0);
}
let roots = cfg.paths.slice();

if (cfg.changed && roots.length === 0) {
    const mods = detectChangedModules();
    for (const m of mods) {
        const d = modToDir(m);
        if (file.exists(d)) roots.push(d);
    }
}
if (roots.length === 0 && cfg.mod) {
    const d = modToDir(cfg.mod);
    if (file.exists(d)) roots.push(d);
}
if (roots.length === 0 && cfg.targets.length > 0) {
    const seen = new Set();
    for (const t of cfg.targets) {
        const m = /^(?:dyna:)?([a-z0-9_-]+)/.exec(t);
        if (m) {
            const d = modToDir(m[1]);
            if (file.exists(d) && !seen.has(d)) {
                seen.add(d);
                roots.push(d);
            }
        }
    }
}
if (roots.length === 0) roots = ["tests"];

const files = collectTestFiles(roots);
if (files.length === 0) {
    console.error("test-runner: no test files matched");
    sys.exit(2);
}

if (cfg.listTargets) {
    const tasks = [];
    for (const f of files) {
        const meta = inspectHeader(f);
        if (!meta.isDynaTest) continue;
        const args = ["--list-targets"];
        for (const t of cfg.targets) args.push("--target=" + t);
        if (cfg.mod) args.push("--module=" + cfg.mod);
        if (cfg.cls) args.push("--class=" + cfg.cls);
        if (cfg.fn) args.push("--fn=" + cfg.fn);
        tasks.push({ id: f, file: f, args, timeoutMs: 15000 });
    }
    const rep = runParallel(tasks, { bin: cfg.bin, jobs: cfg.jobs });
    for (const r of rep.results) {
        if (r.stdout.trim()) print(r.stdout.trim());
    }
    sys.exit(0);
}

const hasGranularFilter = cfg.targets.length > 0 || !!cfg.cls || !!cfg.fn || !!cfg.tag;
const tasks = [];
for (let repIdx = 0; repIdx < cfg.repeat; repIdx++) {
    for (const f of files) {
        const meta = inspectHeader(f);
        if (!meta.isDynaTest && hasGranularFilter) continue;
        const args = [];
        if (meta.isDynaTest) {
            for (const t of cfg.targets) args.push("--target=" + t);
            if (cfg.mod) args.push("--module=" + cfg.mod);
            if (cfg.cls) args.push("--class=" + cfg.cls);
            if (cfg.fn) args.push("--fn=" + cfg.fn);
            if (cfg.kase) args.push("--case=" + cfg.kase);
            if (cfg.tag) args.push("--tag=" + cfg.tag);
            if (cfg.seed !== null) args.push("--seed=" + cfg.seed);
            if (cfg.reporter) args.push("--reporter=" + cfg.reporter);
            if (hasGranularFilter || cfg.mod || cfg.kase) args.push("--none-ok");
            if (cfg.json) args.push("--json");
            if (cfg.verbose) args.push("--verbose");
        } else {
            if (cfg.kase) args.push("--case=" + cfg.kase, "--none-ok");
        }
        const id = cfg.repeat > 1 ? `${f}#${repIdx + 1}` : f;
        tasks.push({
            id,
            file: f,
            flags: meta.testHooks ? ["--test-hooks"] : undefined,
            args,
            isolation: meta.isolation,
            timeoutMs: cfg.timeoutMs,
        });
    }
}

const rep = runParallel(tasks, {
    bin: cfg.bin,
    jobs: cfg.jobs,
    timeoutMs: cfg.timeoutMs,
    bail: cfg.bail,
    onResult(r) {
        if (!r.ok || cfg.verbose) {
            const tag = r.ok ? "PASS" : (r.timedOut ? "TIME" : "FAIL");
            const rssMb = (r.maxRssBytes / (1024 * 1024)).toFixed(1);
            print(`${tag} ${r.id} (${r.durationMs.toFixed(0)}ms, cpu ${r.cpuMs.toFixed(0)}ms, rss ${rssMb}MiB)`);
            if (!r.ok) {
                const lines = (r.stdout + "\n" + r.stderr).split("\n").filter((l) => /FAIL:|Error:|threw/.test(l)).slice(0, 8);
                for (const l of lines) print("  " + l);
            }
        }
    },
});

const peakRss = rep.results.reduce((m, r) => Math.max(m, r.maxRssBytes), 0);
const totalCpu = rep.results.reduce((s, r) => s + r.cpuMs, 0);
print(`test-runner: ${rep.passed}/${rep.total} passed, ${rep.failed} failed, ${rep.timedOut} timed out (${(rep.durationMs / 1000).toFixed(2)}s wall, ${(totalCpu / 1000).toFixed(2)}s cpu, peak rss ${(peakRss / (1024 * 1024)).toFixed(1)}MiB)`);
if (cfg.json) print(JSON.stringify({ total: rep.total, passed: rep.passed, failed: rep.failed, timedOut: rep.timedOut, durationMs: rep.durationMs }));
if (rep.failed > 0) sys.exit(1);
